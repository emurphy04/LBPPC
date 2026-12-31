/* libSceSaveData on host directories:
 *   <user>/savedata/<user id>/<title id>/<dir name>/        files the game writes
 *   <user>/savedata/<user id>/<title id>/<dir name>.sce_sys/ param.bin, icon0.png
 *   <user>/savedata/<user id>/<title id>.memory/memory.dat  SaveDataMemory
 * A mounted directory appears to the guest as /savedata0../savedata15.
 * Metadata lives beside the directory so the guest's own files are untouched. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef _WIN32
#include <ftw.h>
#endif

#define ERR_PARAMETER ((int32_t)0x809F0000)
#define ERR_NOT_INITIALIZED ((int32_t)0x809F0001)
#define ERR_BUSY ((int32_t)0x809F0003)
#define ERR_NOT_MOUNTED ((int32_t)0x809F0004)
#define ERR_EXISTS ((int32_t)0x809F0007)
#define ERR_NOT_FOUND ((int32_t)0x809F0008)
#define ERR_INTERNAL ((int32_t)0x809F000B)
#define ERR_MOUNT_FULL ((int32_t)0x809F000C)
#define ERR_BAD_MOUNTED ((int32_t)0x809F000D)
#define ERR_INVALID_USER ((int32_t)0x809F0011)
#define ERR_MEMORY_NOT_READY ((int32_t)0x809F0012)
#define MODE_RDONLY 1
#define MODE_CREATE 4
#define MODE_COPY_ICON 16
#define MODE_CREATE2 32
#define SLOTS 16

typedef struct { char data[10]; char pad[6]; } TitleId;
typedef struct { char data[32]; } DirName;
typedef struct { char data[16]; } MountPoint;
typedef struct {
    char title[128], subtitle[128], detail[1024];
    uint32_t user_param; int32_t pad;
    int64_t mtime;
    uint8_t reserved[32];
} Param;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; const void *fingerprint;
                 uint64_t blocks; uint32_t mode; uint8_t reserved[32]; } Mount1;
typedef struct { int32_t user; int32_t pad; const DirName *dir; uint64_t blocks; uint32_t mode;
                 uint8_t reserved[32]; int32_t pad2; } Mount2;
typedef struct { MountPoint point; uint64_t required_blocks; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; } MountResult;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t unused;
                 uint8_t reserved[32]; int32_t pad2; } Delete;
typedef struct { int32_t user; int32_t pad; const TitleId *title; const DirName *dir; uint32_t key, order;
                 uint8_t reserved[32]; } SearchCond;
typedef struct { uint64_t blocks, free_blocks; uint8_t reserved[32]; } SearchInfo;
typedef struct { uint32_t hits; int32_t pad; DirName *names; uint32_t names_capacity, set_count;
                 Param *params; SearchInfo *infos; uint8_t reserved[12]; int32_t pad2; } SearchResult;
typedef struct { const void *buffer; uint64_t buffer_size, data_size; uint8_t reserved[32]; } Icon;
_Static_assert(sizeof(Param)==1328,"OrbisSaveDataParam layout");
_Static_assert(sizeof(Mount1)==80 && sizeof(Mount2)==64,"OrbisSaveDataMount layouts");
_Static_assert(sizeof(MountResult)==64,"OrbisSaveDataMountResult layout");
_Static_assert(sizeof(SearchCond)==64 && sizeof(SearchResult)==56,"dir name search layouts");

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int initialized;
static char title_id[16]="UNKNOWN";
static struct { int used; char host[700], meta[700]; } slots[SLOTS];
static char memory_path[720];
static uint64_t memory_size;
static size_t mounts_done, memory_writes;

void runtime_savedata_configure(const char *title) {
    /* lbppc: the save folder's name, from param.sfo (INSTALL_DIR_SAVEDATA or TITLE_ID): only a plain ID such as
       CUSA00473 is used as one; anything else (a slash, "..") keeps the default. */
    if (!title || !*title) return;
    for (const char *p=title;*p;++p)
        if (!((*p>='A' && *p<='Z') || (*p>='a' && *p<='z') || (*p>='0' && *p<='9') || *p=='_' || *p=='-')) {
            fprintf(stderr,"Saves: \"%s\" from param.sfo is not a save folder name; using %s\n",title,title_id);
            return;
        }
    snprintf(title_id,sizeof(title_id),"%s",title);
}

static int make_dirs(const char *path) {
    char buffer[700];
    snprintf(buffer,sizeof(buffer),"%s",path);
    for (char *p=buffer+1;*p;++p) if (*p=='/') { *p=0; mkdir(buffer,0755); *p='/'; }
    return mkdir(buffer,0755) && errno!=EEXIST ? -1 : 0;
}
/* lbppc: the save file the launcher chose (LBPPC_SAVE_DIR: <user>/saves/<name>/savedata); else <user>/savedata, the
 * one save file of 0.1.3 and before ("Main"). Only the game's progress is per save file: settings, DLC, the online
 * account and caches are shared. */
static const char *save_base(void) {
    static char base[600];
    if (!base[0]) {
        const char *chosen=getenv("LBPPC_SAVE_DIR");
        if (chosen && *chosen && !strstr(chosen,"..")) snprintf(base,sizeof(base),"%s",chosen);
        else snprintf(base,sizeof(base),"%s/savedata",runtime_file_user_dir());
        const char *name=getenv("LBPPC_SAVE_NAME");
        printf("Runtime: save file %s\n",chosen && *chosen && name && *name ? name : "Main");
    }
    return base;
}
static void root(int32_t user, const char *title, char *out, size_t size) {
    const int n=snprintf(out,size,"%s/%d/%s",save_base(),user,title && *title ? title : title_id);
    if (n<0 || (size_t)n>=size) printf("Runtime: save folder path too long (%d bytes), cut to %s\n",n,out);
}
static int valid_name(const char *name, size_t max) {
    size_t n=strnlen(name,max);
    if (!n || n==max) return 0;
    for (size_t i=0;i<n;++i) if (name[i]=='/' || name[i]=='\\' || (name[i]=='.' && (i==0 || name[i-1]=='.'))) return 0;
    return 1;
}
/* lbppc: a file of ours beside a save (param.bin, icon0.png, memory.dat) is written to a copy that then replaces it in
 * one step, as the game's own save files are (runtime_file.c): a crash or a full disk leaves the old one whole. */
#define TEMP_SUFFIX ".bbtmp"
static int write_whole(const char *path, const void *data, size_t size) {
    char temp[760];
    snprintf(temp,sizeof(temp),"%s" TEMP_SUFFIX,path);
    FILE *f=fopen(temp,"wb");
    int e=f ? 0 : errno;
    if (f) {
        errno=0;
        if ((size && fwrite(data,1,size,f)!=size) || fflush(f) || fsync(fileno(f))) e=errno ? errno : EIO;
        if (fclose(f) && !e) e=errno ? errno : EIO;
        if (!e) e=runtime_file_replace(temp,path);
        if (e) unlink(temp);
    }
    if (e) fprintf(stderr,"Runtime: %s not written (%s); the old one is kept\n",path,strerror(e));
    return e;
}
static int write_param(const char *meta, const Param *p) {
    char path[700]; snprintf(path,sizeof(path),"%s/param.bin",meta);
    Param copy=*p; copy.mtime=time(NULL);
    return write_whole(path,&copy,sizeof(copy));
}
static int read_param(const char *meta, Param *p) {
    char path[700]; snprintf(path,sizeof(path),"%s/param.bin",meta);
    memset(p,0,sizeof(*p));
    FILE *f=fopen(path,"rb");
    if (!f) return -1;
    size_t n=fread(p,sizeof(*p),1,f); fclose(f);
    if (n!=1) memset(p,0,sizeof(*p)); /* lbppc: cut short (a crash in an older version): none of it is used */
    struct stat st;
    if (!stat(path,&st)) p->mtime=st.st_mtime;
    return n==1 ? 0 : -1;
}
#ifdef _WIN32
static void remove_tree(const char *path) { compat_remove_tree(path); }
#else
static int remove_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw; return remove(path);
}
static void remove_tree(const char *path) { nftw(path,remove_entry,16,FTW_DEPTH|FTW_PHYS); }
#endif

/* lbp3 (merge M-R8; LittleBigPlanet 3 PC runtime_savedata.c): a save's param (title, subtitle, date) for the save
 * list; 0 when it exists. */
_Static_assert(sizeof(Param)==RUNTIME_SAVE_PARAM_SIZE,"OrbisSaveDataParam size");
int runtime_savedata_param(int32_t user, const char *dir, void *param) {
    if (!dir || !valid_name(dir,32)) return -1;
    char base[600], meta[680];
    root(user,NULL,base,sizeof(base));
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir);
    return read_param(meta,(Param *)param);
}
/* Host path of a save's icon0.png (its picture in the save list); 0 when named. */
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size) {
    if (!dir || !valid_name(dir,32)) return -1;
    char base[600];
    root(user,NULL,base,sizeof(base));
    snprintf(out,size,"%s/%s.sce_sys/icon0.png",base,dir);
    return 0;
}
/* lbppc: whether a save folder holds any file. The game creates the folder, then writes its file: a crash between the
 * two left an empty folder, which the game took for a damaged save. A folder without files counts as no save. */
static int has_files(const char *path, int depth) {
    DIR *d=opendir(path);
    int found=0;
    for (struct dirent *e; d && !found && (e=readdir(d));) {
        const size_t n=strlen(e->d_name), t=strlen(TEMP_SUFFIX);
        if (!strcmp(e->d_name,".") || !strcmp(e->d_name,"..") || (n>t && !strcmp(e->d_name+n-t,TEMP_SUFFIX))) continue;
        char child[1024]; struct stat st;
        if ((size_t)snprintf(child,sizeof(child),"%s/%s",path,e->d_name)>=sizeof(child) || stat(child,&st)) continue;
        found=S_ISDIR(st.st_mode) ? depth<4 && has_files(child,depth+1) : 1;
    }
    if (d) closedir(d);
    return found;
}
/* With the lock held. */
static int is_mounted(const char *host) {
    for (int i=0;i<SLOTS;++i) if (slots[i].used && !strcmp(slots[i].host,host)) return 1;
    return 0;
}
/* lbppc: saves the game created in this session. It may create one, unmount it before writing a file, and mount it
 * again to write (a second local player's first save does): that empty folder is a save, not one left by an
 * interrupted save. Only an empty folder from an earlier session counts as no save. With the lock held. */
enum { MADE_MAX=64 };
static char made[MADE_MAX][640];
static int made_count;
static int made_now(const char *host) {
    for (int i=0;i<made_count;++i) if (!strcmp(made[i],host)) return 1;
    return 0;
}
static void note_made(const char *host) {
    if (made_now(host)) return;
    snprintf(made[made_count<MADE_MAX ? made_count++ : MADE_MAX-1],sizeof(made[0]),"%s",host);
}
static int counts_as_save(const char *host) { return is_mounted(host) || made_now(host) || has_files(host,0); }
static ABI int32_t save_initialize(const void *param) { (void)param; initialized=1; return 0; }
static ABI int32_t save_terminate(void) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    initialized=0; return 0;
}
static int32_t mount(int32_t user, const char *title, const DirName *dir, uint32_t mode, MountResult *result) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (user<0) return ERR_INVALID_USER;
    if (!dir || !result || !valid_name(dir->data,sizeof(dir->data))) return ERR_PARAMETER;
    char base[600], host[640], meta[680];
    root(user,title,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,dir->data);
    struct stat st;
    pthread_mutex_lock(&lock);
    const int mounted=is_mounted(host), there=!stat(host,&st) && S_ISDIR(st.st_mode);
    const int exists=there && counts_as_save(host);
    if (there && !exists) printf("Runtime: save data '%s' is an empty folder (a save interrupted earlier); taken as no save\n",dir->data);
    const int32_t refused=(mode & MODE_CREATE) && exists ? ERR_EXISTS
        : !(mode & (MODE_CREATE|MODE_CREATE2)) && !exists ? ERR_NOT_FOUND : mounted ? ERR_BAD_MOUNTED : 0;
    if (refused) { pthread_mutex_unlock(&lock); return refused; }
    int slot=-1;
    for (int i=0;i<SLOTS && slot<0;++i) if (!slots[i].used) slot=i;
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_MOUNT_FULL; }
    if (!exists && (make_dirs(host) || make_dirs(meta))) { pthread_mutex_unlock(&lock); return ERR_INTERNAL; }
    if (!exists) { Param empty={0}; if (write_param(meta,&empty)) { pthread_mutex_unlock(&lock); return ERR_INTERNAL; } }
    if (!exists) note_made(host);
    slots[slot].used=1;
    snprintf(slots[slot].host,sizeof(slots[slot].host),"%s",host);
    snprintf(slots[slot].meta,sizeof(slots[slot].meta),"%s",meta);
    memset(result,0,sizeof(*result));
    char point[32];
    snprintf(point,sizeof(point),"/savedata%d",slot&15);
    memcpy(result->point.data,point,strlen(point)+1);
    result->status=exists ? 0 : 1; /* CREATED */
    runtime_file_mount(result->point.data,host);
    ++mounts_done;
    pthread_mutex_unlock(&lock);
    printf("Runtime: save data '%s' mounted at %s (%s%s)\n",dir->data,result->point.data,
           exists ? "existing" : "created",(mode & MODE_RDONLY) ? ", read-only" : "");
    return 0;
}
static ABI int32_t save_mount(const Mount1 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    return mount(m->user,m->title ? m->title->data : NULL,m->dir,m->mode,result);
}
static ABI int32_t save_mount2(const Mount2 *m, MountResult *result) {
    if (!m) return ERR_PARAMETER;
    return mount(m->user,NULL,m->dir,m->mode,result);
}
static int slot_of(const MountPoint *point) {
    if (!point || strncmp(point->data,"/savedata",9)) return -1;
    int slot=atoi(point->data+9);
    return slot>=0 && slot<SLOTS && slots[slot].used ? slot : -1;
}
static struct timespec last_umount;
/* Whether a save was unmounted in the last second: another part may follow. */
static int mounted_lately(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC,&now);
    pthread_mutex_lock(&lock);
    const int lately=last_umount.tv_sec && now.tv_sec-last_umount.tv_sec<=1;
    pthread_mutex_unlock(&lock);
    return lately;
}
static ABI int32_t save_umount(const MountPoint *point) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot>=0) { runtime_file_unmount(point->data); slots[slot].used=0; clock_gettime(CLOCK_MONOTONIC,&last_umount); }
    pthread_mutex_unlock(&lock);
    return slot>=0 ? 0 : ERR_NOT_FOUND;
}
int runtime_savedata_mounted(void) {
    pthread_mutex_lock(&lock);
    int used=0;
    for (int i=0;i<SLOTS;++i) used+=slots[i].used;
    pthread_mutex_unlock(&lock);
    return used;
}
/* lbppc (GitHub #110): the game saves in steps (a level, then the profile that lists it), each its own mount. Ended
 * between two, the parts don't belong together. Waits until nothing was mounted for half a second, at most max_ms. */
void runtime_savedata_finish(int max_ms) {
    int waited=0, quiet=0;
    if (!runtime_savedata_mounted() && !mounted_lately()) return;
    while (quiet<500 && waited<max_ms) {
        usleep(10000);
        waited+=10;
        quiet=runtime_savedata_mounted() ? 0 : quiet+10;
    }
    printf("Runtime: waited %d ms for a save before closing%s\n",waited,quiet<500 ? "; it is still being written" : "");
    fflush(stdout);
}
static ABI int32_t save_set_param(const MountPoint *point, uint32_t type, const void *buffer, uint64_t size) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    if (slot<0) { pthread_mutex_unlock(&lock); return ERR_NOT_MOUNTED; }
    Param p; read_param(slots[slot].meta,&p);
    switch (type) {
    case 0: if (size<sizeof(Param)) goto bad; memcpy(&p,buffer,sizeof(p)); break;     /* ALL */
    case 1: snprintf(p.title,sizeof(p.title),"%.*s",(int)size,(const char *)buffer); break;
    case 2: snprintf(p.subtitle,sizeof(p.subtitle),"%.*s",(int)size,(const char *)buffer); break;
    case 3: snprintf(p.detail,sizeof(p.detail),"%.*s",(int)size,(const char *)buffer); break;
    case 4: if (size<4) goto bad; memcpy(&p.user_param,buffer,4); break;
    default: goto bad;
    }
    const int failed=write_param(slots[slot].meta,&p);
    pthread_mutex_unlock(&lock);
    return failed ? ERR_INTERNAL : 0;
bad:
    pthread_mutex_unlock(&lock);
    return ERR_PARAMETER;
}
static ABI int32_t save_icon(const MountPoint *point, const Icon *icon) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!icon || !icon->buffer) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    int slot=slot_of(point);
    int32_t r=ERR_NOT_MOUNTED;
    if (slot>=0) {
        char path[700]; snprintf(path,sizeof(path),"%s/icon0.png",slots[slot].meta);
        r=write_whole(path,icon->buffer,icon->data_size) ? ERR_INTERNAL : 0;
    }
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t save_delete(const Delete *d) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!d || !d->dir || !valid_name(d->dir->data,sizeof(d->dir->data))) return ERR_PARAMETER;
    char base[600], host[640], meta[680];
    root(d->user,d->title ? d->title->data : NULL,base,sizeof(base));
    snprintf(host,sizeof(host),"%s/%s",base,d->dir->data);
    snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,d->dir->data);
    struct stat st;
    pthread_mutex_lock(&lock);
    const int32_t refused=stat(host,&st) ? ERR_NOT_FOUND : is_mounted(host) ? ERR_BUSY : 0;
    if (refused) { pthread_mutex_unlock(&lock); return refused; }
    /* lbppc: renamed first, then removed file by file: a crash in between leaves no half save under the old name. The
     * leftover is removed by the next delete of the same save. */
    char gone[700];
    snprintf(gone,sizeof(gone),"%s" TEMP_SUFFIX,host);
    if (!stat(gone,&st)) remove_tree(gone);
    if (!rename(host,gone)) remove_tree(gone);
    else remove_tree(host);
    remove_tree(meta);
    const int left=!stat(host,&st);
    pthread_mutex_unlock(&lock);
    if (left) { fprintf(stderr,"Runtime: save data '%s' could not be deleted\n",d->dir->data); return ERR_INTERNAL; }
    printf("Runtime: save data '%s' deleted\n",d->dir->data);
    return 0;
}
/* SQL-LIKE pattern: % any run, _ one character. */
static int like(const char *s, const char *p) {
    if (!*p) return !*s;
    if (*p=='%') { for (;;++s) { if (like(s,p+1)) return 1; if (!*s) return 0; } }
    return *s && (*p=='_' || *p==*s) && like(s+1,p+1);
}
typedef struct { char name[32]; Param param; } Entry;
static uint32_t sort_key, sort_order;
static int compare(const void *a, const void *b) {
    const Entry *x=a, *y=b;
    int c = sort_key==1 ? (x->param.user_param>y->param.user_param)-(x->param.user_param<y->param.user_param)
          : sort_key==3 ? (x->param.mtime>y->param.mtime)-(x->param.mtime<y->param.mtime)
          : strcmp(x->name,y->name);
    return sort_order ? -c : c;
}
static ABI int32_t save_search(const SearchCond *cond, SearchResult *result) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!cond || !result) return ERR_PARAMETER;
    char base[600];
    root(cond->user,cond->title ? cond->title->data : NULL,base,sizeof(base));
    Entry *entries=NULL; size_t count=0, capacity=0;
    DIR *d=opendir(base);
    for (struct dirent *e; d && (e=readdir(d));) {
        size_t n=strlen(e->d_name);
        if (e->d_name[0]=='.' || n>=32 || (n>8 && !strcmp(e->d_name+n-8,".sce_sys"))) continue;
        if (cond->dir && cond->dir->data[0] && !like(e->d_name,cond->dir->data)) continue;
        const size_t t=strlen(TEMP_SUFFIX);
        if (n>t && !strcmp(e->d_name+n-t,TEMP_SUFFIX)) continue; /* a delete interrupted */
        char host[680]; snprintf(host,sizeof(host),"%s/%s",base,e->d_name);
        pthread_mutex_lock(&lock);
        const int empty=!counts_as_save(host);
        pthread_mutex_unlock(&lock);
        if (empty) continue;
        if (count==capacity) { capacity=capacity ? capacity*2 : 16; entries=realloc(entries,capacity*sizeof(*entries)); }
        snprintf(entries[count].name,32,"%s",e->d_name);
        char meta[680]; snprintf(meta,sizeof(meta),"%s/%s.sce_sys",base,e->d_name);
        read_param(meta,&entries[count].param);
        ++count;
    }
    if (d) closedir(d);
    sort_key=cond->key; sort_order=cond->order;
    if (count) qsort(entries,count,sizeof(*entries),compare);
    result->hits=(uint32_t)count;
    uint32_t set=count<result->names_capacity ? (uint32_t)count : result->names_capacity;
    for (uint32_t i=0;i<set;++i) {
        if (result->names) memcpy(result->names[i].data,entries[i].name,32);
        if (result->params) result->params[i]=entries[i].param;
        if (result->infos) { memset(&result->infos[i],0,sizeof(SearchInfo)); result->infos[i].blocks=32768; result->infos[i].free_blocks=16384; }
    }
    result->set_count=set;
    free(entries);
    return 0;
}
/* SaveDataMemory: one fixed-size blob per user/title. */
static ABI int32_t memory_setup(int32_t user, uint64_t size, const Param *param) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!size) return ERR_PARAMETER;
    char base[600], dir[640];
    root(user,NULL,base,sizeof(base));
    snprintf(dir,sizeof(dir),"%s.memory",base);
    if (make_dirs(dir)) return ERR_INTERNAL;
    pthread_mutex_lock(&lock);
    snprintf(memory_path,sizeof(memory_path),"%s/memory.dat",dir);
    FILE *f=fopen(memory_path,"r+b");
    if (!f) f=fopen(memory_path,"w+b");
    int32_t r=ERR_INTERNAL;
    if (f) {
        fseek(f,0,SEEK_END);
        if ((uint64_t)ftell(f)<size && ftruncate(fileno(f),(off_t)size)) goto done;
        memory_size=size; r=0;
    done:
        fclose(f);
    }
    if (!r && param) write_param(dir,param);
    pthread_mutex_unlock(&lock);
    if (!r) printf("Runtime: save data memory ready (%llu bytes)\n",(unsigned long long)size);
    return r;
}
static int32_t memory_io(void *buffer, uint64_t size, int64_t offset, int write) {
    if (!initialized) return ERR_NOT_INITIALIZED;
    if (!buffer || offset<0) return ERR_PARAMETER;
    pthread_mutex_lock(&lock);
    if (!memory_size) { pthread_mutex_unlock(&lock); return ERR_MEMORY_NOT_READY; }
    if ((uint64_t)offset+size>memory_size) { pthread_mutex_unlock(&lock); return ERR_PARAMETER; }
    int32_t r=ERR_INTERNAL;
    FILE *f=fopen(memory_path,"rb");
    if (write) {
        /* lbppc: the whole blob with the new part, written as one file. */
        unsigned char *all=calloc(1,memory_size);
        const size_t had=all && f ? fread(all,1,memory_size,f) : 0;
        const int bad=!all || !f || (had<memory_size && ferror(f));
        if (f) fclose(f);
        if (!bad) { memcpy(all+offset,buffer,size); r=write_whole(memory_path,all,memory_size) ? ERR_INTERNAL : 0; }
        free(all);
    } else {
        if (f && !fseek(f,offset,SEEK_SET) && fread(buffer,1,size,f)==size) r=0;
        if (f) fclose(f);
    }
    if (!r && write) ++memory_writes;
    pthread_mutex_unlock(&lock);
    return r;
}
static ABI int32_t memory_get(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,0); }
static ABI int32_t memory_set(int32_t user, void *buffer, uint64_t size, int64_t offset) { (void)user; return memory_io(buffer,size,offset,1); }

static const RuntimeExport exports[]={
    {"sceSaveDataInitialize",save_initialize}, {"sceSaveDataInitialize2",save_initialize},
    {"sceSaveDataInitialize3",save_initialize}, {"sceSaveDataTerminate",save_terminate},
    {"sceSaveDataMount",save_mount}, {"sceSaveDataMount2",save_mount2}, {"sceSaveDataUmount",save_umount},
    {"sceSaveDataSetParam",save_set_param}, {"sceSaveDataSaveIcon",save_icon}, {"sceSaveDataDelete",save_delete},
    {"sceSaveDataDirNameSearch",save_search},
    {"sceSaveDataSetupSaveDataMemory",memory_setup}, {"sceSaveDataGetSaveDataMemory",memory_get},
    {"sceSaveDataSetSaveDataMemory",memory_set},
};
uintptr_t runtime_savedata_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_savedata_report(void) { printf("Runtime: save data mounts=%zu, memory writes=%zu\n",mounts_done,memory_writes); }

