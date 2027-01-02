/* Saves stay whole (src/runtime_file.c, src/runtime_savedata.c): a crash, a kill, a failed write or another program
 * holding the file never leaves a half-written save in place of a good one. */
#define _GNU_SOURCE
#include "../src/runtime.h"
#include <errno.h>
#ifdef _WIN32
#include <io.h>
#endif
#include <unistd.h>
/* The disk has room for this many more bytes; <0: enough. */
static int64_t disk_left=-1;
static ssize_t disk_write(int h,const void *buffer,size_t size) {
    if (disk_left<0) return write(h,buffer,size);
    if (!disk_left) { errno=ENOSPC; return -1; }
    if (size>(uint64_t)disk_left) size=(size_t)disk_left;
    disk_left-=(int64_t)size;
    return write(h,buffer,size);
}
#define write disk_write
#include "../src/runtime_file.c"
#undef write
#include <assert.h>
#ifdef _WIN32
#include <process.h>
#else
#include <signal.h>
#include <sys/wait.h>
#endif
#undef NDEBUG
static int32_t guest_errno;
int32_t *runtime_errno(void) { return &guest_errno; }
int32_t runtime_guest_errno(int e) { return e; }
uintptr_t runtime_lookup(const RuntimeExport *table,size_t n,const char *name) {
    for (size_t i=0;i<n;++i) if (!strcmp(table[i].name,name)) return (uintptr_t)table[i].function;
    return 0;
}
/* The guest's structures (runtime_savedata.c). */
typedef struct { int32_t user,pad; const char *title,*dir; const void *fingerprint; uint64_t blocks; uint32_t mode; uint8_t reserved[36]; } MountArg;
typedef struct { char point[16]; uint64_t blocks; uint32_t unused,status; uint8_t reserved[32]; } MountOut;
typedef struct { int32_t user,pad; const char *title,*dir; uint8_t reserved[40]; } DeleteArg;
typedef struct { int32_t user,pad; const char *title,*dir; uint32_t key,order; uint8_t reserved[32]; } SearchArg;
typedef struct { uint32_t hits; int32_t pad; char (*names)[32]; uint32_t capacity,set; void *params,*infos; uint8_t reserved[16]; } SearchOut;
typedef struct { const void *buffer; uint64_t buffer_size,data_size; uint8_t reserved[32]; } IconArg;
#define CALL(name,type,...) (((int32_t (ABI *) type)runtime_savedata_resolve(name))(__VA_ARGS__))
#define NOT_FOUND ((int32_t)0x809F0008)
#define BUSY ((int32_t)0x809F0003)
#define SIZE (1u<<20)
#define WR (1|0x200|0x400) /* O_WRONLY|O_CREAT|O_TRUNC */

static char base[400];
static unsigned char data[SIZE];
static int32_t mount_save(const char *dir,uint32_t mode,char *point) {
    char name[32]={0}; snprintf(name,sizeof(name),"%s",dir);
    MountArg a={.user=1,.dir=name,.blocks=100,.mode=mode}; MountOut out;
    const int32_t r=CALL("sceSaveDataMount",(const MountArg *,MountOut *),&a,&out);
    if (!r) snprintf(point,16,"%.15s",out.point);
    return r;
}
static void unmount(const char *point) {
    char p[16]; snprintf(p,sizeof(p),"%s",point);
    assert(!CALL("sceSaveDataUmount",(const char *),p));
}
static int32_t delete_save(const char *dir) {
    char name[32]={0}; snprintf(name,sizeof(name),"%s",dir);
    DeleteArg a={.user=1,.dir=name};
    return CALL("sceSaveDataDelete",(const DeleteArg *),&a);
}
static uint32_t found(void) {
    char names[16][32];
    SearchArg a={.user=1}; SearchOut out={.names=names,.capacity=16};
    assert(!CALL("sceSaveDataDirNameSearch",(const SearchArg *,SearchOut *),&a,&out));
    return out.hits;
}
static char *guest(const char *point,const char *file) { static char p[2][64]; static int i; i^=1; snprintf(p[i],64,"%s/%s",point,file); return p[i]; }
static const char *host_path(const char *file) { static char p[700]; snprintf(p,sizeof(p),"%s/savedata/1/UNKNOWN/%s",base,file); return p; }
/* A folder, as an earlier session that stopped after making it would have left it. */
static int mkdir_p(const char *path) { return mkdir(path,0755) && errno!=EEXIST; }
static int begin(const char *path,int value) {
    memset(data,value,SIZE);
    const int fd=(int)do_open(path,WR,0644);
    assert(fd>=0 && do_write(fd,data,SIZE)==SIZE);
    return fd;
}
/* The byte a whole save file is made of, -1 when there is none; a mixed or short file fails the test. */
static int whole(const char *host) {
    FILE *f=fopen(host,"rb");
    if (!f) return -1;
    assert(fread(data,1,SIZE,f)==SIZE && fgetc(f)==EOF);
    fclose(f);
    for (size_t i=1;i<SIZE;++i) assert(data[i]==data[0]);
    return data[0];
}
/* The other process: saves as the game does (a new revision, then the old one deleted) until it is killed. */
static int saver(void) {
    char point[16];
    for (int n=1;;n=n%250+1) {
        assert(!mount_save("KILLED",2|32,point));
        assert(!do_close(begin(guest(point,"level"),n)));
        char param[1328]; memset(param,n,sizeof(param));
        assert(!CALL("sceSaveDataSetParam",(const char *,uint32_t,const void *,uint64_t),point,0,param,sizeof(param)));
        unmount(point);
    }
}
static void *save_two_parts(void *first) {
    usleep(200000);
    unmount(first);
    usleep(200000);
    char point[16];
    assert(!mount_save("NEXT",2|32,point) && !do_close(begin(guest(point,"b"),2)));
    usleep(300000);
    unmount(point);
    return NULL;
}
static void run_and_kill(const char *self,int ms) {
#ifdef _WIN32
    const intptr_t child=_spawnl(_P_NOWAIT,self,"save-writes-test","saver",base,NULL);
    assert(child!=-1);
    Sleep((DWORD)ms);
    TerminateProcess((HANDLE)child,1); WaitForSingleObject((HANDLE)child,INFINITE); CloseHandle((HANDLE)child);
#else
    const pid_t child=fork();
    if (!child) { execl(self,"save-writes-test","saver",base,(char *)NULL); _exit(1); }
    usleep((useconds_t)ms*1000);
    kill(child,SIGKILL); waitpid(child,NULL,0);
#endif
}
#ifdef _WIN32
static void *let_go(void *handle) { Sleep(300); CloseHandle((HANDLE)handle); return NULL; }
#endif
int main(int argc,char **argv) {
    char root[]="out/save-writes-XXXXXX";
    if (argc>2) snprintf(base,sizeof(base),"%s",argv[2]);
    else { assert(mkdtemp(root)); snprintf(base,sizeof(base),"%s",root); }
    char dir[500]; snprintf(dir,sizeof(dir),"%s/savedata",base);
#ifdef _WIN32
    _putenv_s("LBPPC_SAVE_DIR",dir);
#else
    setenv("LBPPC_SAVE_DIR",dir,1);
#endif
    assert(!CALL("sceSaveDataInitialize3",(const void *),NULL));
    if (argc>2) return saver();
    char point[16];
    assert(mount_save("LEVEL",2,point)==NOT_FOUND);
    assert(!mount_save("LEVEL",2|32,point));
    assert(!do_close(begin(guest(point,"a"),1)) && whole(host_path("LEVEL/a"))==1);

    /* The old file is there, whole, until the new one is closed. */
    int fd=begin(guest(point,"a"),2);
    assert(whole(host_path("LEVEL/a"))==1);
    assert(!do_close(fd) && whole(host_path("LEVEL/a"))==2);

    /* A write that failed: the old file stays, and the game is told. */
    fd=begin(guest(point,"a"),3);
    const int good=files[fd].host;
#ifdef _WIN32
    files[fd].host=open(host_path("LEVEL/a"),O_RDONLY|O_BINARY);
#else
    files[fd].host=open(host_path("LEVEL/a"),O_RDONLY);
#endif
    assert(do_write(fd,data,16)<0);
    close(files[fd].host); files[fd].host=good;
    assert(do_close(fd)<0 && whole(host_path("LEVEL/a"))==2);

    /* A disk that fills up in the middle of a write: the same. */
    fd=begin(guest(point,"a"),3);
    disk_left=1000;
    assert(do_write(fd,data,16)==16 && do_write(fd,data,SIZE)==984);
    disk_left=-1;
    assert(do_close(fd)<0 && whole(host_path("LEVEL/a"))==2);

    /* Two writers of one file (a level copy while it is saved): one of them whole, never a mix. */
    fd=begin(guest(point,"a"),4);
    const int other=begin(guest(point,"a"),5);
    assert(!do_close(fd) && whole(host_path("LEVEL/a"))==4);
    assert(!do_close(other) && whole(host_path("LEVEL/a"))==5);

    /* Deleted while being written: stays deleted. Renamed: the writer's file has the new name. */
    fd=begin(guest(point,"b"),6);
    assert(!path_op(guest(point,"b"),2,0) && !do_close(fd) && whole(host_path("LEVEL/b"))==-1);
    fd=begin(guest(point,"b"),7);
    assert(!do_rename(guest(point,"b"),guest(point,"c")) && !do_close(fd));
    assert(whole(host_path("LEVEL/b"))==-1 && whole(host_path("LEVEL/c"))==7);
#ifdef _WIN32
    /* Another program (a virus scanner) has the file open for a moment. */
    HANDLE held=CreateFileA(host_path("LEVEL/a"),GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    assert(held!=INVALID_HANDLE_VALUE);
    fd=begin(guest(point,"a"),8);
    pthread_t thread; assert(!pthread_create(&thread,NULL,let_go,held));
    assert(!do_close(fd) && whole(host_path("LEVEL/a"))==8);
    pthread_join(thread,NULL);
#endif
    /* Title and picture. */
    const IconArg icon={.buffer=data,.buffer_size=SIZE,.data_size=SIZE};
    memset(data,9,SIZE);
    assert(!CALL("sceSaveDataSaveIcon",(const char *,const IconArg *),point,&icon) && whole(host_path("LEVEL.sce_sys/icon0.png"))==9);
    assert(!CALL("sceSaveDataSetParam",(const char *,uint32_t,const void *,uint64_t),point,1,"A title",8));
    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    assert(!runtime_savedata_param(1,"LEVEL",param) && !strcmp((char *)param,"A title"));

    /* Not deleted while in use; deleted whole after. */
    assert(delete_save("LEVEL")==BUSY && whole(host_path("LEVEL/c"))==7);
    unmount(point);
    assert(found()==1 && !delete_save("LEVEL") && !found() && delete_save("LEVEL")==NOT_FOUND);

    /* A crash between making the folder and writing the file (an empty folder left by an earlier session): no save,
     * instead of a damaged one. */
    assert(!mkdir_p(host_path("NEW")) && !mkdir_p(host_path("NEW.sce_sys")));
    assert(!found() && mount_save("NEW",1,point)==NOT_FOUND);
    assert(!mount_save("NEW",2|4,point) && !do_close(begin(guest(point,"a"),1)));
    unmount(point);
    assert(found()==1 && !delete_save("NEW"));

    /* A save made in this session is one before it holds a file: the game creates it, unmounts it, and mounts it again
     * to write (a second local player's first save does). */
    assert(!mount_save("MADE",2|32,point));
    unmount(point);
    assert(found()==1 && !mount_save("MADE",2,point) && !do_close(begin(guest(point,"a"),3)));
    unmount(point);
    assert(whole(host_path("MADE/a"))==3 && !delete_save("MADE") && !found());

    /* Closing the game waits for a save in progress and for the part that follows it, not without one. */
    assert(!mount_save("NEW",2|4,point) && !do_close(begin(guest(point,"a"),1)));
    pthread_t saving; assert(!pthread_create(&saving,NULL,save_two_parts,point));
    runtime_savedata_finish(10000);
    assert(!runtime_savedata_mounted() && whole(host_path("NEXT/b"))==2);
    pthread_join(saving,NULL);
    assert(!delete_save("NEW") && !delete_save("NEXT"));

    /* The memory blob keeps the rest when a part is written. */
    char part[4]="abc", back[4]={0};
    assert(!CALL("sceSaveDataSetupSaveDataMemory",(int32_t,uint64_t,const void *),1,4096,NULL));
    assert(!CALL("sceSaveDataSetSaveDataMemory",(int32_t,void *,uint64_t,int64_t),1,part,4,100));
    part[0]='x';
    assert(!CALL("sceSaveDataSetSaveDataMemory",(int32_t,void *,uint64_t,int64_t),1,part,4,200));
    assert(!CALL("sceSaveDataGetSaveDataMemory",(int32_t,void *,uint64_t,int64_t),1,back,4,100) && !strcmp(back,"abc"));

    /* Killed at any moment: always the last whole save. */
    for (int i=0;i<60 && whole(host_path("KILLED/level"))<1;++i) run_and_kill(argv[0],500); /* a slow PC needs longer to start */
    for (int i=0;i<25;++i) {
        run_and_kill(argv[0],60+i*15);
        const int value=whole(host_path("KILLED/level"));
        assert(value>0);
        const int listed=!runtime_savedata_param(1,"KILLED",param);
        for (int k=1;listed && k<1280;++k) assert(param[k]==param[0]);
        assert(!mount_save("KILLED",1,point));
        unmount(point);
    }
    printf("save writes: ok (25 of 25 kills found a whole save)\n");
    return 0;
}
