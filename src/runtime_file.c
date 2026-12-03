/* Guest file system: PS4 mount points mapped onto host directories.
 *   /app0, /hostapp  -> game package root (read-only by convention)
 *   /temp0, /download0, /data, and mounts added by SaveData -> user directory
 * Guest descriptors are small integers in our own table; stdio 0-2 pass through.
 * Paths containing ".." components are rejected rather than normalized. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
/* 64-bit sizes and times; directories are never opened as CRT descriptors. */
typedef struct _stat64 HostStat;
#define host_stat(path,s) _stat64(path,s)
#define host_fstat(fd,s) _fstat64(fd,s)
#define host_lseek _lseeki64
#define O_DIRECTORY 0x40000000 /* bbport marker, removed before _open */
#else
typedef struct stat HostStat;
#define host_stat(path,s) stat(path,s)
#define host_fstat(fd,s) fstat(fd,s)
#define host_lseek lseek
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define MAX_FILES 1024
#define MAX_MOUNTS 16

typedef struct { int64_t sec, nsec; } GuestTimespec;
typedef struct {
    uint32_t dev, ino;
    uint16_t mode, nlink;
    uint32_t uid, gid, rdev;
    GuestTimespec atime, mtime, ctime;
    int64_t size, blocks;
    uint32_t blksize, flags, gen;
    int32_t lspare;
    GuestTimespec birthtime;
} GuestStat;
_Static_assert(sizeof(GuestStat)==120,"FreeBSD stat layout");

typedef struct { char *names; size_t count, *offsets; unsigned char *types; } Listing;
/* commit: a save file opened for writing is written to a temporary copy (temp), which replaces
 * the file (commit) in one rename when closed: a crash or a kill mid-save leaves the old file
 * (from bbport 0.5, deadinside28#64). */
/* lbppc: game files shown changed without changing them (scripts/quit_menu.py writes out/file_edits.bin, which
 * LBPPC_FILE_EDITS names): a file of the recorded size reads as its first `cut` bytes, then `tail`, with `patches`
 * written over the result. Reads, seeks and stats all see that file (`total` bytes). */
typedef struct { uint64_t at; uint32_t size; const unsigned char *bytes; } FilePatch;
typedef struct { char path[128]; uint64_t original, cut, total; const unsigned char *tail; uint32_t patch_count; FilePatch *patches; } FileEdit;
static FileEdit *edits;
static size_t edit_count;
typedef struct { int used, host, dirty; Listing *dir; size_t position; char path[512]; char host_path[1024];
                 char *commit, *temp; const FileEdit *edit; uint64_t edit_position; } File;
typedef struct { char guest[64]; char host[512]; } Mount;
static File files[MAX_FILES];
static Mount mounts[MAX_MOUNTS];
static size_t mount_count, opens, reads, writes, missing;
static uint64_t bytes_read;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;

static int save_path(const char *p) { return p && !strncmp(p,"/savedata",9); }
static int temp_name(const char *name) {
    size_t n=strlen(name);
    return n>6 && !strcmp(name+n-6,".bbtmp");
}
/* Copies left by a crash (none of them open): removed when their directory is mounted. Called
 * with the lock held. */
static void remove_stale_temps(const char *dir,int depth) {
    DIR *d=opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e=readdir(d));) {
        if (e->d_name[0]=='.') continue;
        char path[1024];
        if ((size_t)snprintf(path,sizeof(path),"%s/%s",dir,e->d_name)>=sizeof(path)) continue;
        if (temp_name(e->d_name)) {
            int open_now=0;
            for (int i=3;i<MAX_FILES;++i) if (files[i].used && files[i].temp && !strcmp(files[i].temp,path)) open_now=1;
            if (!open_now && !unlink(path)) printf("Runtime: removed %s (a save interrupted earlier; the file it would have replaced is intact)\n",path);
        } else if (depth<4) {
            struct stat st;
            if (!stat(path,&st) && S_ISDIR(st.st_mode)) remove_stale_temps(path,depth+1);
        }
    }
    closedir(d);
}

int runtime_file_mount(const char *guest,const char *host) {
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) if (!strcmp(mounts[i].guest,guest)) {
        snprintf(mounts[i].host,sizeof(mounts[i].host),"%s",host);
        pthread_mutex_unlock(&lock); return 0;
    }
    if (mount_count==MAX_MOUNTS || strlen(guest)>=64 || strlen(host)>=512) { pthread_mutex_unlock(&lock); return -1; }
    snprintf(mounts[mount_count].guest,64,"%s",guest);
    snprintf(mounts[mount_count].host,512,"%s",host);
    ++mount_count;
    if (save_path(guest)) remove_stale_temps(host,0);
    pthread_mutex_unlock(&lock);
    return 0;
}
void runtime_file_unmount(const char *guest) {
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) if (!strcmp(mounts[i].guest,guest)) {
        mounts[i]=mounts[--mount_count]; break;
    }
    pthread_mutex_unlock(&lock);
}
static int take(const unsigned char **p,const unsigned char *end,void *out,size_t n) {
    if ((size_t)(end-*p)<n) return 0;
    if (out) memcpy(out,*p,n);
    *p+=n;
    return 1;
}
/* out/file_edits.bin: "LBPEDIT1", a count, then per file its path (relative to /app0), recorded size, cut, tail and
 * patches, little-endian. Kept for the whole run: the edits point into it. */
static void load_edits(void) {
    const char *name=getenv("LBPPC_FILE_EDITS");
    FILE *f=name && *name && !edits ? fopen(name,"rb") : NULL;
    if (!f) return;
    unsigned char *data=NULL;
    long size=fseek(f,0,SEEK_END) ? -1 : ftell(f);
    if (size>12 && !fseek(f,0,SEEK_SET) && (data=malloc((size_t)size)) && fread(data,1,(size_t)size,f)!=(size_t)size) { free(data); data=NULL; }
    fclose(f);
    if (!data || memcmp(data,"LBPEDIT1",8)) { free(data); fprintf(stderr,"Runtime: %s is not a file edit list\n",name); return; }
    const unsigned char *p=data+8, *end=data+size;
    uint32_t count=0;
    take(&p,end,&count,4);
    FileEdit *list=calloc(count ? count : 1,sizeof(*list));
    size_t ok=0;
    for (uint32_t i=0;list && i<count;++i,++ok) {
        FileEdit *e=&list[i];
        uint16_t length=0; uint64_t tail=0;
        if (!take(&p,end,&length,2) || length>=sizeof(e->path) || !take(&p,end,e->path,length) ||
            !take(&p,end,&e->original,8) || !take(&p,end,&e->cut,8) || !take(&p,end,&tail,8) ||
            e->cut>e->original || (e->tail=p, !take(&p,end,NULL,tail)) || !take(&p,end,&e->patch_count,4)) break;
        e->total=e->cut+tail;
        if (!(e->patches=calloc(e->patch_count ? e->patch_count : 1,sizeof(FilePatch)))) break;
        uint32_t j=0;
        for (;j<e->patch_count;++j) {
            FilePatch *patch=&e->patches[j];
            if (!take(&p,end,&patch->at,8) || !take(&p,end,&patch->size,4) || patch->at+patch->size>e->total ||
                (patch->bytes=p, !take(&p,end,NULL,patch->size))) break;
        }
        if (j<e->patch_count) break;
    }
    if (!list || ok<count) { fprintf(stderr,"Runtime: %s is damaged; game files are shown as they are\n",name); return; }
    edits=list; edit_count=count;
    for (size_t i=0;i<count;++i) printf("Runtime: %s shown edited (%llu bytes)\n",list[i].path,(unsigned long long)list[i].total);
}
/* The edit for a guest path, when the host file is the size it was made for (another version of the game is left
 * alone). */
static const FileEdit *edit_for(const char *guest,uint64_t host_size) {
    if (!guest) return NULL;
    if (!strncmp(guest,"/app0/",6)) guest+=6;
    else if (!strncmp(guest,"/hostapp/",9)) guest+=9;
    else if (guest[0]=='/') return NULL;
    for (size_t i=0;i<edit_count;++i)
        if (!strcasecmp(guest,edits[i].path) && host_size==edits[i].original) return &edits[i];
    return NULL;
}
static int64_t edited_pread(const FileEdit *e,int h,void *buffer,uint64_t size,int64_t offset) {
    if (offset<0) return -EINVAL;
    if ((uint64_t)offset>=e->total) return 0;
    if (size>e->total-(uint64_t)offset) size=e->total-(uint64_t)offset;
    uint64_t done=0;
    if ((uint64_t)offset<e->cut) {
        const uint64_t own=size<e->cut-(uint64_t)offset ? size : e->cut-(uint64_t)offset;
        while (done<own) {
            ssize_t n=pread(h,(char *)buffer+done,own-done,offset+(int64_t)done);
            if (n<0) return -errno;
            if (!n) break;
            done+=(uint64_t)n;
        }
        if (done<own) size=done;
    }
    if (done<size) { memcpy((char *)buffer+done,e->tail+((uint64_t)offset+done-e->cut),size-done); done=size; }
    for (uint32_t i=0;i<e->patch_count;++i) {
        const FilePatch *p=&e->patches[i];
        const uint64_t from=p->at>(uint64_t)offset ? p->at : (uint64_t)offset;
        const uint64_t to=p->at+p->size<(uint64_t)offset+done ? p->at+p->size : (uint64_t)offset+done;
        if (from<to) memcpy((char *)buffer+(from-(uint64_t)offset),p->bytes+(from-p->at),to-from);
    }
    return (int64_t)done;
}

static char user_root[512]="user";
/* lbppc: the update kept in a folder of its own, as shadPS4 keeps it (--update): /app0 and /hostapp read each file
 * from it when it has one, else from the game's folder; directory listings hold both. Neither folder is ever
 * written (game_path: game mounts are read-only). */
static char update_root[512];
/* LBPPC_FILE_TRACE=1 (or "paths") logs every path the game looks up, with the host file and folder it
 * resolves to; LBPPC_FILE_TRACE=reads (or "all") also logs each read and pread. Unset or 0: silent. */
static int file_trace_paths(void) {
    static int enabled=-1;
    if (enabled<0) {
        const char *value=getenv("LBPPC_FILE_TRACE");
        enabled=value && value[0] && strcmp(value,"0");
    }
    return enabled;
}
static int file_trace_reads(void) {
    static int enabled=-1;
    if (enabled<0) {
        const char *value=getenv("LBPPC_FILE_TRACE");
        enabled=value && (!strcmp(value,"reads") || !strcmp(value,"all"));
    }
    return enabled;
}
static void host_folder(const char *path,char *out,size_t size) {
    snprintf(out,size,"%s",path);
    char *slash=strrchr(out,'/');
    if (slash && slash!=out) *slash=0;
}
/* "update" when the host path was read from the update folder instead of the game's folder. */
static int under_root(const char *path,const char *root) {
    size_t n=strlen(root);
    return !strncmp(path,root,n) && (path[n]=='/' || !path[n]);
}
static const char *trace_origin(const char *guest,const char *host) {
    if (update_root[0] && host && under_root(host,update_root)) return "update";
    if (!guest || guest[0]!='/' || under_root(guest,"/app0") || under_root(guest,"/hostapp")) return "game";
    return "user";
}
static void trace_path(const char *op,const char *guest,const char *host,int error) {
    if (!file_trace_paths() || !guest) return;
    if (!host || !host[0]) {
        const char *where=error==EROFS ? "<read-only game path>" : "<no host path>";
        if (error) printf("Runtime: file trace: %s %s -> %s (%s)\n",op,guest,where,strerror(error));
        else printf("Runtime: file trace: %s %s -> %s\n",op,guest,where);
        return;
    }
    char folder[1024];
    host_folder(host,folder,sizeof(folder));
    const char *origin=trace_origin(guest,host);
    if (error)
        printf("Runtime: file trace: %s %s -> %s [%s folder %s] (%s)\n",
               op,guest,host,origin,folder,strerror(error));
    else
        printf("Runtime: file trace: %s %s -> %s [%s folder %s]\n",
               op,guest,host,origin,folder);
}
void runtime_file_set_update(const char *dir) {
    snprintf(update_root,sizeof(update_root),"%s",dir ? dir : "");
    if (update_root[0]) {
        printf("Runtime: update %s read over /app0\n",update_root);
        if (file_trace_paths()) printf("Runtime: file trace: update folder %s\n",update_root);
    }
}
const char *runtime_file_user_dir(void) { return user_root; }
void runtime_file_configure(const char *app0,const char *user) {
    char path[600];
    load_edits();
    snprintf(user_root,sizeof(user_root),"%s",user);
    runtime_file_mount("/app0",app0);
    runtime_file_mount("/hostapp",app0);
    const char *writable[]={"temp0","download0","data"};
    mkdir(user,0755);
    for (int i=0;i<3;++i) {
        snprintf(path,sizeof(path),"%s/%s",user,writable[i]);
        mkdir(path,0755);
        char guest[32]; snprintf(guest,sizeof(guest),"/%s",writable[i]);
        runtime_file_mount(guest,path);
    }
    if (file_trace_paths()) {
        printf("Runtime: file trace: /app0 and /hostapp -> %s [game folder]\n",app0);
        printf("Runtime: file trace: /temp0, /download0 and /data -> %s [user folder]\n",user);
    }
}
/* lbppc (#52): the PS4 finds game files whatever their capital letters (/app0/Chunk1_001.farc is chunk1_001.farc);
 * Linux file systems tell them apart, and some extraction tools change them. A game file path that doesn't exist as
 * written is looked up again one part at a time, each part that isn't there replaced by the directory entry that
 * differs from it only in case (the same length, so in place). The first `keep` bytes (the mount's host folder) are
 * left as they are. Returns 1 when the path exists afterwards; on Windows (no case) 0 without looking. */
#ifdef _WIN32
static int fold_case(char *path,size_t keep) { (void)path; (void)keep; return 0; }
#else
#include <strings.h>
static int fold_case(char *path,size_t keep) {
    size_t n=strlen(path);
    if (keep>n) return 0;
    HostStat s;
    for (size_t at=keep;at<n;) {
        while (path[at]=='/') ++at;
        if (at>=n) break;
        size_t end=at;
        while (end<n && path[end]!='/') ++end;
        const char saved=path[end];
        path[end]=0;
        int found=!host_stat(path,&s);
        if (!found) {
            /* the parent: everything before this part */
            char parent[1024];
            if (at>=sizeof(parent)) { path[end]=saved; return 0; }
            memcpy(parent,path,at); parent[at]=0;
            if (!at) snprintf(parent,sizeof(parent),".");
            DIR *dir=opendir(parent);
            struct dirent *entry;
            while (dir && !found && (entry=readdir(dir)))
                if (strlen(entry->d_name)==end-at && !strcasecmp(entry->d_name,path+at)) {
                    memcpy(path+at,entry->d_name,end-at);
                    found=1;
                }
            if (dir) closedir(dir);
        }
        path[end]=saved;
        if (!found) return 0;
        at=end;
    }
    return !host_stat(path,&s);
}
#endif
/* Resolve a guest path to a host path; returns 0 or a host errno. */
static int translate_path(const char *guest,char *out,size_t size,int overlay) {
    if (!guest || !*guest) return ENOENT;
    char buffer[1024];
    if (guest[0]!='/') snprintf(buffer,sizeof(buffer),"/app0/%s",guest);
    else snprintf(buffer,sizeof(buffer),"%s",guest);
    for (const char *p=buffer;(p=strstr(p,".."));p+=2)
        if ((p==buffer || p[-1]=='/') && (p[2]==0 || p[2]=='/')) return EACCES;
    pthread_mutex_lock(&lock);
    size_t best=0; const Mount *m=NULL;
    for (size_t i=0;i<mount_count;++i) {
        size_t n=strlen(mounts[i].guest);
        if (!strncmp(buffer,mounts[i].guest,n) && (buffer[n]=='/' || !buffer[n]) && n>best) { best=n; m=&mounts[i]; }
    }
    int result=0, app0=0;
    size_t host_length=0;
    if (!m) result=ENOENT;
    else if ((size_t)snprintf(out,size,"%s%s",m->host,buffer+best)>=size) result=ENAMETOOLONG;
    else {
        app0=!strcmp(m->guest,"/app0") || !strcmp(m->guest,"/hostapp");
        host_length=strlen(m->host);
    }
    pthread_mutex_unlock(&lock);
    int found=0;
    if (!result && app0 && overlay && update_root[0]) {
        char candidate[1024]; HostStat file;
        if ((size_t)snprintf(candidate,sizeof(candidate),"%s%s",update_root,buffer+best)<sizeof(candidate) &&
            (!host_stat(candidate,&file) || fold_case(candidate,strlen(update_root)))) {
            found=1;
            if ((size_t)snprintf(out,size,"%s",candidate)>=size) result=ENAMETOOLONG;
        }
    }
    if (!result && app0 && !found) {
        HostStat file;
        if (host_stat(out,&file)) fold_case(out,host_length);
    }
    if (!result && strstr(out,"/dvdroot_ps4/")) {
        const char *language=getenv("BB_LANGUAGE");
        if (language && !strcmp(language,"17")) {
            /* Some game paths use the Portuguese or English fallback directory. */
            const char *folders[]={"/msg/porpt/","/menu/porpt/","/msg/engus/","/menu/engus/"};
            for (size_t i=0;i<sizeof(folders)/sizeof(folders[0]);++i) {
                char *segment=strstr(out,folders[i]);
                if (!segment) continue;
                char *folder=segment+strlen(folders[i])-6;
                char original[5];
                memcpy(original,folder,5);
                memcpy(folder,"porbr",5);
                HostStat file;
                if (host_stat(out,&file)) memcpy(folder,original,5);
                break;
            }
        }
        /* Voice tracks are independent of the game's text language. */
        const char *voice=getenv("BB_VOICE_LANGUAGE");
        const char *codes[]={"eng","ptb","ded","esa","ese","frf","iti","jaj"};
        int valid=0;
        for (size_t i=0;i<sizeof(codes)/sizeof(codes[0]);++i)
            if (voice && !strcmp(voice,codes[i])) { valid=1; break; }
        if (valid && strstr(out,"/dvdroot_ps4/sound/")) {
            char *suffix=strrchr(out,'_');
            if (suffix && strlen(suffix)==8 && !strcmp(suffix+4,".fsb")) {
                int localized=0;
                for (size_t i=0;i<sizeof(codes)/sizeof(codes[0]);++i)
                    if (!strncmp(suffix+1,codes[i],3)) { localized=1; break; }
                if (localized) {
                    char original[3];
                    memcpy(original,suffix+1,3);
                    memcpy(suffix+1,voice,3);
                    HostStat file;
                    if (host_stat(out,&file)) memcpy(suffix+1,original,3);
                }
            }
        }
    }
    if (result==ENOENT) fprintf(stderr,"Runtime: no mount for guest path %s\n",guest);
    return result;
}
/* LBP3's voices for a language the copy doesn't have (#35: the US copy carries only English and French story voices,
 * so in Spanish, German and the rest the characters were silent): the English recording instead of nothing. Only
 * paths that don't exist are changed:
 *   /gamedata/audio/<language>/<bank>_<xxx>.fsb   -> /gamedata/audio/<bank>_eng.fsb
 *   /gamedata/audio/<language>/<bank>.fsb         -> /gamedata/audio/<bank>.fsb
 *   /gamedata/audio/dialogue/<language>/<rest>    -> /gamedata/audio/dialogue/<rest>  */
static int english_voice(const char *guest,char *english,size_t size) {
    static const char *languages[]={"arabic","braz_portuguese","danish","dutch","finnish","french","german","italian",
        "latam_spanish","norwegian","polish","portuguese","russian","spanish","swedish"};
    const char *audio=strstr(guest,"/gamedata/audio/");
    if (!audio) return 0;
    const char *rest=audio+strlen("/gamedata/audio/");
    int dialogue=!strncmp(rest,"dialogue/",9);
    const char *folder=dialogue ? rest+9 : rest;
    for (size_t i=0;i<sizeof(languages)/sizeof(*languages);++i) {
        size_t n=strlen(languages[i]);
        if (strncmp(folder,languages[i],n) || folder[n]!='/') continue;
        const char *file=folder+n+1;
        if (!*file || (!dialogue && strchr(file,'/'))) return 0;
        int keep=(int)(folder-guest); /* everything before the language folder */
        size_t len=strlen(file);
        if (!dialogue && len>8 && file[len-8]=='_' && !strcmp(file+len-4,".fsb"))
            return (size_t)snprintf(english,size,"%.*s%.*s_eng.fsb",keep,guest,(int)(len-8),file)<size;
        return (size_t)snprintf(english,size,"%.*s%s",keep,guest,file)<size;
    }
    return 0;
}
static int game_path(const char *p);
/* The PS4 mounts ignore case. A dump may keep a different spelling from the one the game asks for
 * (LBP3 asks for Chunk1_001.farc, its extracted files are chunk1_001.farc), so after an exact miss
 * look for the entry that differs only by case. Only the read-only game folders are resolved this
 * way; saves and other writable paths keep their exact names. */
static int find_ignoring_case(const char *folder,const char *name,char *out,size_t size) {
    DIR *d=opendir(folder);
    if (!d) return ENOENT;
    int result=ENOENT;
    for (struct dirent *e;(e=readdir(d));) {
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..") || strcasecmp(e->d_name,name)) continue;
        result=(size_t)snprintf(out,size,"%s/%s",folder,e->d_name)>=size ? ENAMETOOLONG : 0;
        break;
    }
    closedir(d);
    return result;
}
/* Resolve relative under root one component at a time, taking the real spelling from the folder
 * when a component is missing only by case. */
static int casefold_path(const char *root,const char *relative,char *out,size_t size) {
    char path[1024];
    if ((size_t)snprintf(path,sizeof(path),"%s",root)>=sizeof(path)) return ENAMETOOLONG;
    const char *p=relative;
    while (*p) {
        while (*p=='/') ++p;
        if (!*p) break;
        const char *end=strchr(p,'/');
        size_t n=end ? (size_t)(end-p) : strlen(p);
        if (n>=NAME_MAX) return ENAMETOOLONG;
        char name[256], next[1024];
        memcpy(name,p,n); name[n]=0;
        if ((size_t)snprintf(next,sizeof(next),"%s/%s",path,name)>=sizeof(next)) return ENAMETOOLONG;
        HostStat entry;
        if (host_stat(next,&entry)) {
            int e=find_ignoring_case(path,name,next,sizeof(next));
            if (e) return e;
        }
        snprintf(path,sizeof(path),"%s",next);
        p=end ? end+1 : p+n;
    }
    if ((size_t)snprintf(out,size,"%s",path)>=size) return ENAMETOOLONG;
    return 0;
}
static int translate_casefold(const char *guest,char *out,size_t size) {
    char buffer[1024];
    if (guest[0]!='/') snprintf(buffer,sizeof(buffer),"/app0/%s",guest);
    else snprintf(buffer,sizeof(buffer),"%s",guest);
    char root[512], update[512];
    size_t best=0; int app0=0, found=0;
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) {
        size_t n=strlen(mounts[i].guest);
        if (!strncmp(buffer,mounts[i].guest,n) && (buffer[n]=='/' || !buffer[n]) && n>best) {
            best=n; found=1;
            snprintf(root,sizeof(root),"%s",mounts[i].host);
            app0=!strcmp(mounts[i].guest,"/app0") || !strcmp(mounts[i].guest,"/hostapp");
        }
    }
    snprintf(update,sizeof(update),"%s",update_root);
    pthread_mutex_unlock(&lock);
    if (!found) return ENOENT;
    if (app0 && update[0] && !casefold_path(update,buffer+best,out,size)) return 0;
    return casefold_path(root,buffer+best,out,size);
}
static int translate(const char *guest,char *out,size_t size) {
    int result=translate_path(guest,out,size,1);
    char english[1024], english_host[1024]; HostStat file;
    int exists=!result && !host_stat(out,&file);
    if (!result && !exists && game_path(guest)) {
        char folded[1024];
        if (!translate_casefold(guest,folded,sizeof(folded))) {
            if ((size_t)snprintf(out,size,"%s",folded)>=size) return ENAMETOOLONG;
            if (file_trace_paths()) printf("Runtime: file trace: %s matched %s (case differs)\n",guest,folded);
            exists=1;
        }
    }
    if (!result && !exists && english_voice(guest,english,sizeof(english)) &&
        !translate_path(english,english_host,sizeof(english_host),1) && !host_stat(english_host,&file) &&
        (size_t)snprintf(out,size,"%s",english_host)<size) {
        static int told;
        if (!told++) printf("Runtime: this copy has no voices for the language, English voices instead (%s)\n",guest);
    }
    return result;
}
static Listing *list_directory(const char *path);
static void free_listing(Listing *l);
/* An /app0 directory read from the update: the game folder's entries it lacks are added (the update holds only the
 * files it changes). */
static void add_base_entries(Listing *l,const char *guest,const char *path) {
    char base[1024];
    if (!update_root[0] || !game_path(guest) || translate_path(guest,base,sizeof(base),0) || !strcmp(base,path)) return;
    Listing *more=list_directory(base);
    if (!more) return;
    size_t bytes=0;
    for (size_t i=0;i<l->count;++i) bytes=l->offsets[i]+strlen(l->names+l->offsets[i])+1;
    for (size_t i=0;i<more->count;++i) {
        const char *name=more->names+more->offsets[i];
        int seen=0;
        for (size_t j=0;j<l->count && !seen;++j) seen=!strcasecmp(name,l->names+l->offsets[j]);
        if (seen) continue;
        size_t n=strlen(name)+1;
        l->offsets=realloc(l->offsets,(l->count+1)*sizeof(size_t));
        l->types=realloc(l->types,l->count+1);
        l->names=realloc(l->names,bytes+n);
        if (!l->offsets || !l->types || !l->names) { fputs("Out of memory listing directory\n",stderr); exit(1); }
        memcpy(l->names+bytes,name,n);
        l->offsets[l->count]=bytes; l->types[l->count]=more->types[i];
        ++l->count; bytes+=n;
    }
    free_listing(more);
}
static int host_flags(int flags) {
    int r;
    switch (flags&3) { case 0: r=O_RDONLY; break; case 1: r=O_WRONLY; break; default: r=O_RDWR; }
    if (flags&0x4) r|=O_NONBLOCK;
    if (flags&0x8) r|=O_APPEND;
    if (flags&0x80) r|=O_SYNC;
    if (flags&0x200) r|=O_CREAT;
    if (flags&0x400) r|=O_TRUNC;
    if (flags&0x800) r|=O_EXCL;
    if (flags&0x20000) r|=O_DIRECTORY;
#ifdef _WIN32
    r|=O_BINARY;
#endif
    return r|O_CLOEXEC;
}
static void free_listing(Listing *l) { if (l) { free(l->names); free(l->offsets); free(l->types); free(l); } }
static Listing *list_directory(const char *path) {
    DIR *d=opendir(path);
    if (!d) return NULL;
    Listing *l=calloc(1,sizeof(*l));
    size_t capacity=0,bytes=0,cap_names=0;
    struct dirent *e;
    while (l && (e=readdir(d))) {
        size_t n=strlen(e->d_name)+1;
        if (l->count==capacity) {
            capacity=capacity ? capacity*2 : 64;
            l->offsets=realloc(l->offsets,capacity*sizeof(size_t));
            l->types=realloc(l->types,capacity);
        }
        if (bytes+n>cap_names) { cap_names=(bytes+n)*2; l->names=realloc(l->names,cap_names); }
        if (!l->offsets || !l->types || !l->names) { fputs("Out of memory listing directory\n",stderr); exit(1); }
        memcpy(l->names+bytes,e->d_name,n);
        l->offsets[l->count]=bytes;
#ifdef _WIN32
        /* MinGW's dirent has no d_type. */
        char child[1100]; HostStat entry;
        snprintf(child,sizeof(child),"%s/%s",path,e->d_name);
        l->types[l->count]=host_stat(child,&entry) ? 0 : S_ISDIR(entry.st_mode) ? 4 : S_ISREG(entry.st_mode) ? 8 : 0;
#else
        unsigned char type=e->d_type;
        if (type==DT_LNK || type==DT_UNKNOWN) {
            struct stat entry;
            if (!fstatat(dirfd(d),e->d_name,&entry,0))
                type=S_ISDIR(entry.st_mode) ? DT_DIR : S_ISREG(entry.st_mode) ? DT_REG : type;
        }
        l->types[l->count]=type==DT_DIR ? 4 : type==DT_REG ? 8 : type==DT_LNK ? 10 : 0;
#endif
        ++l->count; bytes+=n;
    }
    closedir(d);
    return l;
}
static void convert_stat(const HostStat *s,GuestStat *g) {
    memset(g,0,sizeof(*g));
    g->dev=(uint32_t)s->st_dev; g->ino=(uint32_t)s->st_ino;
    g->nlink=(uint16_t)s->st_nlink;
    g->size=s->st_size;
#ifdef _WIN32
    /* FreeBSD mode bits: directories rwxr-xr-x, files rw-r--r--. */
    g->mode=(uint16_t)(S_ISDIR(s->st_mode) ? 0040755 : 0100644);
    g->blocks=(s->st_size+511)/512; g->blksize=4096;
    g->atime=(GuestTimespec){s->st_atime,0};
    g->mtime=(GuestTimespec){s->st_mtime,0};
    g->ctime=(GuestTimespec){s->st_ctime,0};
#else
    g->mode=(uint16_t)s->st_mode;
    g->blocks=s->st_blocks; g->blksize=(uint32_t)s->st_blksize;
    g->atime=(GuestTimespec){s->st_atim.tv_sec,s->st_atim.tv_nsec};
    g->mtime=(GuestTimespec){s->st_mtim.tv_sec,s->st_mtim.tv_nsec};
    g->ctime=(GuestTimespec){s->st_ctim.tv_sec,s->st_ctim.tv_nsec};
#endif
    g->birthtime=g->ctime;
}
static File *get(int fd) {
    if (fd<3 || fd>=MAX_FILES || !files[fd].used) return NULL;
    return &files[fd];
}
static void trace_read(int fd,int64_t offset,uint64_t size,int64_t result) {
    if (!file_trace_reads()) return;
    File *f=get(fd);
    if (!f) {
        printf("Runtime: file trace: read fd %d offset %lld size %llu -> %lld\n",
               fd,(long long)offset,(unsigned long long)size,(long long)result);
        return;
    }
    printf("Runtime: file trace: read %s -> %s offset %lld size %llu -> %lld\n",
           f->path,f->host_path[0] ? f->host_path : "<none>",(long long)offset,
           (unsigned long long)size,(long long)result);
}
/* BB_AUDIO_TRACE=1: sound file opens and failed reads (missing game sounds). */
static int audio_trace(void) { static int v=-1; if (v<0) { const char *e=getenv("BB_AUDIO_TRACE"); v=e && e[0]=='1'; } return v; }
/* Game mounts (including linked mod overlays) are read-only. Saves use other mounts. */
static int game_path(const char *p) {
    if (!p || !*p) return 0;
    if (*p!='/') return 1;
    return (!strncmp(p,"/app0",5) && (!p[5] || p[5]=='/')) ||
           (!strncmp(p,"/hostapp",8) && (!p[8] || p[8]=='/'));
}
/* BB_SAVE_TRACE=1: every operation on save files (/savedataN). */
static int save_trace(void) { static int v=-1; if (v<0) { const char *e=getenv("BB_SAVE_TRACE"); v=e && e[0]=='1'; } return v; }
/* Saves (/savedataN): see File. The copy starts as the old file unless the open truncates. */
static unsigned temp_serial;
static int copy_contents(int from,int to) {
    char buffer[65536];
    for (;;) {
        int n=(int)read(from,buffer,sizeof(buffer));
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return n<0 ? -1 : 0;
        for (int done=0; done<n;) {
            int w=(int)write(to,buffer+done,(unsigned)(n-done));
            if (w<0 && errno==EINTR) continue;
            if (w<0) return -1;
            done+=w;
        }
    }
}
/* A save file open for writing is its copy to the operations by path too (the game stats the
 * file it is writing, which may not exist yet: it renames the old one to its backup first). */
static void current_copy(char *path,size_t size,int write) {
    pthread_mutex_lock(&lock);
    for (int i=3;i<MAX_FILES;++i)
        if (files[i].used && files[i].commit && !strcmp(files[i].commit,path)) { snprintf(path,size,"%s",files[i].temp); files[i].dirty|=write; break; }
    pthread_mutex_unlock(&lock);
}
/* Returns the descriptor of the copy, or -(errno). */
static int open_for_commit(const char *path,const char *source,int flags,int mode,char **commit,char **temp) {
    int hf=host_flags(flags)&~O_DIRECTORY;
#ifdef _WIN32
    const int file_mode=_S_IREAD|_S_IWRITE;
    (void)mode;
#else
    const int file_mode=mode ? mode : 0644;
#endif
    struct stat s;
    int exists=!stat(source,&s);
    if (exists && !S_ISREG(s.st_mode)) { int h=open(path,hf,file_mode); return h<0 ? -errno : h; }
    if (exists && (hf&O_CREAT) && (hf&O_EXCL)) return -EEXIST;
    if (!exists && !(hf&O_CREAT)) return -ENOENT;
    size_t n=strlen(path)+32;
    char *t=malloc(n), *c=strdup(path);
    if (!t || !c) { free(t); free(c); return -ENOMEM; }
    snprintf(t,n,"%s.%u.bbtmp",path,__atomic_add_fetch(&temp_serial,1,__ATOMIC_RELAXED));
#ifdef _WIN32
    int out=open(t,O_WRONLY|O_CREAT|O_TRUNC|O_BINARY,file_mode);
#else
    int out=open(t,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,exists ? (int)(s.st_mode&07777) : file_mode);
#endif
    int e=out<0 ? errno : 0;
    if (!e && exists && !(hf&O_TRUNC)) {
#ifdef _WIN32
        int in=open(source,O_RDONLY|O_BINARY);
#else
        int in=open(source,O_RDONLY|O_CLOEXEC);
#endif
        if (in<0 || copy_contents(in,out)) e=errno ? errno : EIO;
        if (in>=0) close(in);
    }
    if (out>=0) close(out);
    int host=e ? -1 : open(t,hf&~(O_CREAT|O_EXCL|O_TRUNC));
    if (host<0) {
        if (!e) e=errno;
        unlink(t); free(t); free(c);
        return -e;
    }
    *commit=c; *temp=t;
    return host;
}
static int commit_file(const File *f) {
    if (!f->dirty) { close(f->host); unlink(f->temp); return 0; } /* opened for writing, not written */
    int e=fsync(f->host) ? errno : 0;
    close(f->host);
#ifdef _WIN32
    /* POSIX rename replaces the old file in one step; MoveFileEx does with REPLACE_EXISTING. */
    if (!e && !MoveFileExA(f->temp,f->commit,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
        e=compat_errno_from_win32(GetLastError());
#else
    if (!e && rename(f->temp,f->commit)) e=errno;
#endif
    if (e) {
        fprintf(stderr,"Runtime: save file %s not replaced (%s); the old one is kept\n",f->path,strerror(e));
        unlink(f->temp);
        return -e;
    }
#ifndef _WIN32
    char dir[1024];
    snprintf(dir,sizeof(dir),"%s",f->commit);
    char *slash=strrchr(dir,'/');
    if (slash) {
        *slash=0;
        int d=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if (d>=0) { fsync(d); close(d); }
    }
#endif
    return 0;
}
/* All operations return >=0 or -(host errno); wrappers adapt the convention. */
static int64_t do_open(const char *guest,int flags,int mode) {
    if (game_path(guest) && (flags & (3|0x8|0x200|0x400|0x800))) {
        trace_path("open",guest,NULL,EROFS);
        return -EROFS;
    }
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) { trace_path("open",guest,NULL,e); return -e; }
    char *commit=NULL, *temp=NULL;
#ifdef _WIN32
    /* Windows cannot open a directory as a CRT descriptor: directories are listings only. */
    (void)mode;
    HostStat s;
    Listing *dir=NULL;
    int host=-1;
    if (!host_stat(path,&s) && S_ISDIR(s.st_mode)) {
        if (flags&3) { trace_path("open",guest,path,EISDIR); return -EISDIR; }
        if (!(dir=list_directory(path))) { trace_path("open",guest,path,EACCES); return -EACCES; }
        add_base_entries(dir,guest,path);
        trace_path("open",guest,path,0);
    } else if (flags&0x20000) {
        e=errno==ENOENT ? ENOENT : ENOTDIR;
        if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
        trace_path("open",guest,path,e);
        return -e;
    } else {
        if (save_path(guest) && (flags&3)) {
            char current[1024];
            snprintf(current,sizeof(current),"%s",path);
            current_copy(current,sizeof(current),0);
            host=open_for_commit(path,current,flags,mode,&commit,&temp);
            if (host<0) { errno=-host; host=-1; }
        } else {
            if (save_path(guest)) current_copy(path,sizeof(path),0);
            host=open(path,host_flags(flags)&~O_DIRECTORY,_S_IREAD|_S_IWRITE);
        }
        if (save_trace() && save_path(guest))
            printf("Save trace: open(%s, flags 0x%x) -> host %d%s%s\n",guest,flags,host,temp ? ", copy " : "",temp ? temp : "");
        if (host<0) {
            e=errno;
            if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
            trace_path("open",guest,path,e);
            return -e;
        }
        if (host_fstat(host,&s)) memset(&s,0,sizeof(s));
        trace_path("open",guest,temp ? temp : path,0);
    }
#else
    int host;
    if (save_path(guest) && (flags&3)) {
        char current[1024];
        snprintf(current,sizeof(current),"%s",path);
        current_copy(current,sizeof(current),0);
        host=open_for_commit(path,current,flags,mode,&commit,&temp);
        if (host<0) { errno=-host; host=-1; }
    } else {
        if (save_path(guest)) current_copy(path,sizeof(path),0);
        host=open(path,host_flags(flags),mode ? mode : 0644);
    }
    if (save_trace() && save_path(guest))
        printf("Save trace: open(%s, flags 0x%x) -> host %d%s%s\n",guest,flags,host,temp ? ", copy " : "",temp ? temp : "");
    if (host<0) {
        e=errno;
        if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
        trace_path("open",guest,path,e);
        return -e;
    }
    struct stat s;
    Listing *dir=NULL;
    if (!fstat(host,&s) && S_ISDIR(s.st_mode)) { dir=list_directory(path); if (dir) add_base_entries(dir,guest,path); }
    trace_path("open",guest,temp ? temp : path,0);
#endif
    const FileEdit *edit=dir || (flags&3) ? NULL : edit_for(guest,(uint64_t)s.st_size);
    pthread_mutex_lock(&lock);
    int fd=-1;
    /* 960-1023 are sockets (runtime_extra.c): descriptors stay below 1024, the size of a game's fd_set. */
    for (int i=3;i<MAX_FILES-64;++i) if (!files[i].used) { fd=i; break; }
    if (fd<0) {
        pthread_mutex_unlock(&lock); if (host>=0) close(host); free_listing(dir);
        if (temp) unlink(temp);
        free(commit); free(temp); return -EMFILE;
    }
    files[fd]=(File){.used=1,.host=host,.dir=dir,.commit=commit,.temp=temp,.edit=edit};
    snprintf(files[fd].path,sizeof(files[fd].path),"%s",guest);
    snprintf(files[fd].host_path,sizeof(files[fd].host_path),"%s",temp ? temp : path);
    ++opens;
    pthread_mutex_unlock(&lock);
    if (audio_trace() && (strstr(guest,"sound/") || strstr(guest,"/audio/"))) /* Bloodborne's sound/, LBP3's audio/ */
        printf("Audio trace: open(%s) -> fd %d, %lld bytes\n",guest,fd,(long long)s.st_size);
    const char *mod_trace=getenv("BB_MOD_TRACE"), *mod_root=getenv("BB_MODS_DIR");
    if (mod_trace && mod_trace[0]=='1' && mod_root) {
        char actual[PATH_MAX],root[PATH_MAX];
        static unsigned traced;
        if (realpath(path,actual) && realpath(mod_root,root)) {
            size_t n=strlen(root);
            if (!strncmp(actual,root,n) && (actual[n]=='/' || actual[n]=='\\') &&
                __atomic_fetch_add(&traced,1,__ATOMIC_RELAXED)<32)
                printf("Mods: open %s -> %s\n",guest,actual);
        }
    }
    return fd;
}
static int64_t do_close(int fd) {
    if (fd>=0 && fd<3) return 0;
    pthread_mutex_lock(&lock);
    File *f=get(fd);
    if (!f) { pthread_mutex_unlock(&lock); return -EBADF; }
    File closed=*f;
    *f=(File){0};
    pthread_mutex_unlock(&lock);
    free_listing(closed.dir);
    int result=0;
    if (closed.temp) result=commit_file(&closed);
    else if (closed.host>=0) close(closed.host);
    if (save_trace() && save_path(closed.path))
        printf("Save trace: close(fd %d, %s)%s -> %d\n",fd,closed.path,closed.temp ? closed.dirty ? " commit" : " unwritten" : "",result);
    free(closed.commit); free(closed.temp);
    return result;
}
static int host_fd(int fd) {
    if (fd>=0 && fd<3) return fd;
    File *f=get(fd);
    return f ? f->host : -1;
}
static int host_fd_written(int fd) {
    if (fd>=0 && fd<3) return fd;
    File *f=get(fd);
    if (!f) return -1;
    if (!f->dirty && save_trace() && save_path(f->path)) printf("Save trace: first write to fd %d (%s)\n",fd,f->path);
    f->dirty=1;
    return f->host;
}
#ifdef _WIN32
/* The CRT reads and writes at most INT_MAX bytes per call. */
static ssize_t host_read(int h,void *buffer,uint64_t size) { return read(h,buffer,(unsigned)(size>0x7ffff000 ? 0x7ffff000 : size)); }
static ssize_t host_write(int h,const void *buffer,uint64_t size) { return write(h,buffer,(unsigned)(size>0x7ffff000 ? 0x7ffff000 : size)); }
#else
#define host_read read
#define host_write write
#endif
/* Pages of the destination may be write-protected for GPU tracking: the kernel's copy then
 * fails with EFAULT instead of faulting to our handler. A user-mode write to each page first
 * goes through the handler, which unprotects it (and records the upcoming write). */
static void touch_for_write(void *buffer,uint64_t size) {
    if (!size) return;
    uintptr_t p=(uintptr_t)buffer & ~(uintptr_t)4095, end=(uintptr_t)buffer+size;
    for (; p<end; p+=4096) {
        volatile unsigned char *b=(volatile unsigned char *)(p<(uintptr_t)buffer ? (uintptr_t)buffer : p);
        *b=*b;
    }
}
/* LBPPC_IO_WATCH=address (test): reads whose destination covers that address are logged. */
static void io_watch(int fd,const void *buffer,uint64_t size,int64_t offset,const char *phase) {
    static uint64_t at=UINT64_MAX, at_end;
    if (at==UINT64_MAX) {
        const char *e=getenv("LBPPC_IO_WATCH"); char *end=NULL;
        at=e ? strtoull(e,&end,0) : 0;
        at_end=e && *end==':' ? strtoull(end+1,NULL,0) : at+1;
    }
    if (!at || at_end<=(uint64_t)(uintptr_t)buffer || at>=(uint64_t)(uintptr_t)buffer+size) return;
    File *f=get(fd);
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    fprintf(stderr,"Runtime: [t=%lld.%06ld, thread %lu] %s read of %llu bytes at offset %lld into %p..%p covers the watched address (fd %d %s)\n",
            (long long)now.tv_sec,now.tv_nsec/1000,(unsigned long)GetCurrentThreadId(),phase,
            (unsigned long long)size,(long long)offset,buffer,(void *)((char *)buffer+size),fd,f ? f->path : "?");
}
static int64_t do_read(int fd,void *buffer,uint64_t size) {
    int h=host_fd(fd);
    if (h<0) return -EBADF;
    io_watch(fd,buffer,size,-1,"start");
    touch_for_write(buffer,size);
    File *f=fd>=3 ? get(fd) : NULL;
    if (f && f->edit) {
        int64_t at=(int64_t)f->edit_position;
        int64_t n=edited_pread(f->edit,h,buffer,size,(int64_t)f->edit_position);
        if (n>0) { f->edit_position+=(uint64_t)n; __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED); }
        trace_read(fd,at,size,n);
        return n;
    }
    int64_t at=-1;
    if (f && file_trace_reads()) at=host_lseek(f->host,0,SEEK_CUR);
    ssize_t n=host_read(h,buffer,size);
    if (n<0) { if (audio_trace()) printf("Audio trace: read(fd %d, %llu) failed, errno %d\n",fd,(unsigned long long)size,errno); trace_read(fd,at,size,-errno); return -errno; }
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    trace_read(fd,at,size,n);
    return n;
}
static int64_t do_pread(int fd,void *buffer,uint64_t size,int64_t offset) {
    int h=host_fd(fd);
    if (h<0) return -EBADF;
    io_watch(fd,buffer,size,offset,"start");
    touch_for_write(buffer,size);
    File *f=fd>=3 ? get(fd) : NULL;
    ssize_t n=f && f->edit ? (ssize_t)edited_pread(f->edit,h,buffer,size,offset) : pread(h,buffer,size,offset);
    if (f && f->edit && n<0) { errno=(int)-n; n=-1; }
    io_watch(fd,buffer,size,offset,"end");
    if (n<0) { if (audio_trace()) printf("Audio trace: pread(fd %d, %llu @%lld) failed, errno %d\n",fd,(unsigned long long)size,(long long)offset,errno); trace_read(fd,offset,size,-errno); return -errno; }
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    trace_read(fd,offset,size,n);
    return n;
}
static int64_t do_write(int fd,const void *buffer,uint64_t size) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
    ssize_t n=host_write(h,buffer,size);
    if (n<0) return -errno;
    __atomic_add_fetch(&writes,1,__ATOMIC_RELAXED);
    return n;
}
static int64_t do_pwrite(int fd,const void *buffer,uint64_t size,int64_t offset) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
    ssize_t n=pwrite(h,buffer,size,offset);
    return n<0 ? -errno : n;
}
static int64_t do_lseek(int fd,int64_t offset,int whence) {
    File *f=get(fd);
    if (!f) return -EBADF;
    if (whence<0 || whence>2) return -EINVAL;
    if (f->dir) {
        /* Directory offsets are entry indices for getdirentries. */
        if (whence==0 && offset>=0) { f->position=(size_t)offset; return offset; }
        return -EINVAL;
    }
    if (f->edit) {
        const int64_t base=whence==0 ? 0 : whence==1 ? (int64_t)f->edit_position : (int64_t)f->edit->total;
        if (offset>0 ? base>INT64_MAX-offset : base+offset<0) return -EINVAL;
        f->edit_position=(uint64_t)(base+offset);
        return base+offset;
    }
    int64_t r=host_lseek(f->host,offset,whence);
    return r<0 ? -errno : r;
}
static int64_t do_fstat(int fd,GuestStat *out) {
    int h=host_fd(fd);
    HostStat s;
#ifdef _WIN32
    if (h<0) { /* directory: a listing only, stat the path it was opened with */
        File *f=get(fd); char path[1024];
        if (!f || !f->dir) return -EBADF;
        if (!out) return -EFAULT;
        if (translate(f->path,path,sizeof(path)) || host_stat(path,&s)) return -EBADF;
        convert_stat(&s,out); return 0;
    }
#else
    if (h<0) return -EBADF;
#endif
    if (!out) return -EFAULT;
    if (host_fstat(h,&s)) return -errno;
    convert_stat(&s,out);
    File *f=fd>=3 ? get(fd) : NULL;
    if (f && f->edit) out->size=(int64_t)f->edit->total;
    return 0;
}
static int64_t do_stat(const char *guest,GuestStat *out) {
    char path[1024]; HostStat s;
    int e=translate(guest,path,sizeof(path));
    if (e) { trace_path("stat",guest,NULL,e); return -e; }
    if (save_path(guest)) current_copy(path,sizeof(path),0);
    if (!out) return -EFAULT;
    if (host_stat(path,&s)) { e=errno; trace_path("stat",guest,path,e); return -e; }
    trace_path("stat",guest,path,0);
    convert_stat(&s,out);
    const FileEdit *edit=S_ISDIR(s.st_mode) ? NULL : edit_for(guest,(uint64_t)s.st_size);
    if (edit) out->size=(int64_t)edit->total;
    return 0;
}
static int64_t do_getdents(int fd,char *buffer,uint64_t size,int64_t *basep) {
    pthread_mutex_lock(&lock);
    File *f=get(fd);
    int64_t result=0;
    if (!f) result=-EBADF;
    else if (!f->dir) result=-EINVAL;
    else if (!buffer) result=-EFAULT;
    else if (size<512) result=-EINVAL;
    else {
        if (basep) *basep=(int64_t)f->position;
        uint64_t written=0;
        while (f->position<f->dir->count) {
            const char *name=f->dir->names+f->dir->offsets[f->position];
            size_t n=strlen(name); if (n>255) n=255;
            uint16_t reclen=(uint16_t)((8+n+1+7)&~(size_t)7);
            if (written+reclen>size) break;
            char *p=buffer+written;
            memset(p,0,reclen);
            uint32_t ino=(uint32_t)f->position+1;
            memcpy(p,&ino,4); memcpy(p+4,&reclen,2);
            p[6]=(char)f->dir->types[f->position]; p[7]=(char)n;
            memcpy(p+8,name,n);
            written+=reclen; ++f->position;
        }
        result=(int64_t)written;
    }
    pthread_mutex_unlock(&lock);
    return result;
}
static int64_t path_op(const char *guest,int op,int mode) {
    if (game_path(guest)) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    int r= op==0 ? mkdir(path,mode ? mode : 0755) : op==1 ? rmdir(path) : unlink(path);
    return r ? -errno : 0;
}
static int64_t do_rename(const char *from,const char *to) {
    if (game_path(from) || game_path(to)) return -EROFS;
    char a[1024],b[1024];
    int e=translate(from,a,sizeof(a));
    if (!e) e=translate(to,b,sizeof(b));
    if (e) return -e;
#ifdef _WIN32
    /* POSIX rename replaces an existing target; the CRT's fails. */
    return MoveFileExA(a,b,MOVEFILE_REPLACE_EXISTING) ? 0 : -compat_errno_from_win32(GetLastError());
#else
    return rename(a,b) ? -errno : 0;
#endif
}
static int64_t do_ftruncate(int fd,int64_t length) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
#ifdef _WIN32
    return _chsize_s(h,length) ? -errno : 0;
#else
    return ftruncate(h,length) ? -errno : 0;
#endif
}
static int64_t do_truncate(const char *guest,int64_t length) {
    if (game_path(guest)) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    if (save_path(guest)) current_copy(path,sizeof(path),1);
#ifdef _WIN32
    int h=open(path,O_RDWR|O_BINARY);
    if (h<0) return -errno;
    int r=_chsize_s(h,length) ? -errno : 0;
    close(h);
    return r;
#else
    return truncate(path,length) ? -errno : 0;
#endif
}
static int64_t do_fsync(int fd) { int h=host_fd(fd); if (h<0) return -EBADF; return fsync(h) ? -errno : 0; }
static int64_t do_access(const char *guest,int mode) {
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) { trace_path("access",guest,NULL,e); return -e; }
    if (save_path(guest)) current_copy(path,sizeof(path),0);
#ifdef _WIN32
    if (access(path,mode&6)) { e=errno; trace_path("access",guest,path,e); return -e; } /* X_OK is invalid for the CRT */
#else
    if (access(path,mode&7)) { e=errno; trace_path("access",guest,path,e); return -e; }
#endif
    trace_path("access",guest,path,0);
    return 0;
}

/* Convention adapters: sceKernel* -> Orbis error codes, POSIX -> -1 + errno. */
static int64_t sce(int64_t r) { return r<0 ? ERR(runtime_guest_errno((int)-r)) : r; }
static int64_t posix(int64_t r) { if (r<0) { *runtime_errno()=runtime_guest_errno((int)-r); return -1; } return r; }
#define PAIR(name,params,args) \
    static ABI int64_t sce_##name params { return sce(do_##name args); } \
    static ABI int64_t posix_##name params { return posix(do_##name args); }
PAIR(open,(const char *p,int f,int m),(p,f,m))
PAIR(close,(int fd),(fd))
PAIR(read,(int fd,void *b,uint64_t n),(fd,b,n))
PAIR(pread,(int fd,void *b,uint64_t n,int64_t o),(fd,b,n,o))
PAIR(write,(int fd,const void *b,uint64_t n),(fd,b,n))
PAIR(pwrite,(int fd,const void *b,uint64_t n,int64_t o),(fd,b,n,o))
PAIR(lseek,(int fd,int64_t o,int w),(fd,o,w))
PAIR(fstat,(int fd,GuestStat *s),(fd,s))
PAIR(stat,(const char *p,GuestStat *s),(p,s))
PAIR(getdents,(int fd,char *b,uint64_t n,int64_t *base),(fd,b,n,base))
PAIR(rename,(const char *a,const char *b),(a,b))
PAIR(ftruncate,(int fd,int64_t l),(fd,l))
PAIR(truncate,(const char *p,int64_t l),(p,l))
PAIR(fsync,(int fd),(fd))
static ABI int64_t posix_access(const char *p,int m) { return posix(do_access(p,m)); }
static ABI int64_t sce_mkdir(const char *p,int m) { return sce(path_op(p,0,m)); }
static ABI int64_t posix_mkdir(const char *p,int m) { return posix(path_op(p,0,m)); }
static ABI int64_t sce_rmdir(const char *p) { return sce(path_op(p,1,0)); }
static ABI int64_t posix_rmdir(const char *p) { return posix(path_op(p,1,0)); }
static ABI int64_t sce_unlink(const char *p) { return sce(path_op(p,2,0)); }
static ABI int64_t posix_unlink(const char *p) { return posix(path_op(p,2,0)); }
static ABI int32_t sce_check_reachability(const char *p) {
    GuestStat s; return (int32_t)sce(do_stat(p,&s));
}

static const RuntimeExport exports[]={
    {"sceKernelOpen",sce_open}, {"open",posix_open}, {"_open",posix_open},
    {"sceKernelClose",sce_close}, {"close",posix_close}, {"_close",posix_close},
    {"sceKernelRead",sce_read}, {"read",posix_read}, {"_read",posix_read},
    {"sceKernelPread",sce_pread}, {"pread",posix_pread},
    {"sceKernelWrite",sce_write}, {"write",posix_write}, {"_write",posix_write},
    {"sceKernelPwrite",sce_pwrite}, {"pwrite",posix_pwrite},
    {"sceKernelLseek",sce_lseek}, {"lseek",posix_lseek},
    {"sceKernelFstat",sce_fstat}, {"fstat",posix_fstat},
    {"sceKernelStat",sce_stat}, {"stat",posix_stat},
    {"sceKernelGetdirentries",sce_getdents}, {"getdirentries",posix_getdents},
    {"sceKernelRename",sce_rename}, {"rename",posix_rename},
    {"sceKernelFtruncate",sce_ftruncate}, {"ftruncate",posix_ftruncate},
    {"sceKernelTruncate",sce_truncate}, {"truncate",posix_truncate},
    {"sceKernelFsync",sce_fsync}, {"fsync",posix_fsync},
    {"access",posix_access}, {"sceKernelCheckReachability",sce_check_reachability},
    {"sceKernelMkdir",sce_mkdir}, {"mkdir",posix_mkdir},
    {"sceKernelRmdir",sce_rmdir}, {"rmdir",posix_rmdir},
    {"sceKernelUnlink",sce_unlink}, {"unlink",posix_unlink},
};
uintptr_t runtime_file_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
/* Host-side helpers for other modules (e.g. SaveData, Fios). */
int64_t runtime_file_open(const char *p,int f,int m) { return do_open(p,f,m); }
int64_t runtime_file_close(int fd) { return do_close(fd); }
/* From LittleBigPlanet 3 PC (merge step S1; their Discord status): the file name of an open Bink movie (.bik, not the
 * placeholder empty_video.bik), i.e. a movie is playing; 0 when none is open. */
int runtime_file_open_movie(char *name, size_t size) {
    int found=0;
    pthread_mutex_lock(&lock);
    for (int i=0;i<MAX_FILES && !found;++i) {
        const File *f=&files[i];
        if (!f->used) continue;
        const size_t n=strlen(f->path);
        if (n<4 || strcasecmp(f->path+n-4,".bik")) continue;
        const char *base=f->path+n;
        while (base>f->path && base[-1]!='/' && base[-1]!='\\') --base;
        if (!strcasecmp(base,"empty_video.bik")) continue;
        if (name && size) snprintf(name,size,"%s",base);
        found=1;
    }
    pthread_mutex_unlock(&lock);
    return found;
}
int64_t runtime_file_read(int fd,void *b,uint64_t n) { return do_read(fd,b,n); }
int64_t runtime_file_pread(int fd,void *b,uint64_t n,int64_t o) { return do_pread(fd,b,n,o); }
int64_t runtime_file_write(int fd,const void *b,uint64_t n) { return do_write(fd,b,n); }
int64_t runtime_file_lseek(int fd,int64_t o,int w) { return do_lseek(fd,o,w); }
int64_t runtime_file_stat(const char *p,void *s) { return do_stat(p,s); }
int64_t runtime_file_fstat(int fd,void *s) { return do_fstat(fd,s); }
int64_t runtime_file_getdents(int fd,char *b,uint64_t n,int64_t *base) { return do_getdents(fd,b,n,base); }
int runtime_file_translate(const char *guest,char *out,size_t size) { return translate(guest,out,size); }
void runtime_file_report(void) {
    printf("Runtime: files opened=%zu, reads=%zu (%llu bytes), writes=%zu, not found=%zu\n",
           opens,reads,(unsigned long long)bytes_read,writes,missing);
}

