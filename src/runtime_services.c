/* System services for an offline, single-user console:
 *   - one local user (id 1) who is logged in but not signed in to PSN;
 *   - network cable unplugged: NetCtl disconnected, sockets unavailable;
 *   - common dialogs complete immediately (no UI is drawn yet);
 *   - the whole package is installed (PlayGo reports every chunk local).
 * Every entry here is an explicit contract; unknown functions still stop. */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/bbgpu.h"
#include "gpu/lbp3gpu.h" /* merge M-R8: the save list (lbp3gpu_choice_*, lbp3gpu_save_chooser) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <SDL3/SDL.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#define USER_ID 1
#define ORBIS_OK 0
#define USER_INVALID_ARGUMENT ((int32_t)0x80960005)
#define USER_NO_EVENT ((int32_t)0x80960007)
#define SYSTEM_NO_EVENT ((int32_t)0x80A10004)
#define SYSTEM_PARAMETER ((int32_t)0x80A10003)
#define NET_CTL_NOT_CONNECTED ((int32_t)0x80412108)
#define NET_CTL_INVALID_ADDR ((int32_t)0x80412107)
#define NP_SIGNED_OUT ((int32_t)0x80550006)
#define NP_INVALID_ARGUMENT ((int32_t)0x80550003)
#define NET_ENETUNREACH ((int32_t)0x80410133)
#define NET_EINVAL ((int32_t)0x80410116)
#define HTTP_NETWORK ((int32_t)0x80431063)
#define DIALOG_NOT_INITIALIZED ((int32_t)0x80B80003)
#define PLAYGO_BAD_HANDLE ((int32_t)0x80B20009)
#define PLAYGO_BAD_POINTER ((int32_t)0x80B2000A)
#define PLAYGO_BAD_SIZE ((int32_t)0x80B2000B)
#define PLAYGO_BAD_CHUNK ((int32_t)0x80B2000C)
#define AUDIO_IN_NOT_OPENED ((int32_t)0x80260109)
#define TROPHY_INVALID ((int32_t)0x80551604)

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int next_id=1;
static int new_id(void) { pthread_mutex_lock(&lock); int id=next_id++; pthread_mutex_unlock(&lock); return id; }
static void note(const char *what) { printf("Runtime: %s\n",what); }

/* ---- UserService ----
 * User 1 is logged in from the start. Local players 2-4 (runtime_pad.c) log in when a further controller joins with
 * Options/Start or PS/Guide (or, with a fixed LBPPC_LOCAL_PLAYERS, when one is given to them) and out when it is gone
 * (runtime_user_login), which queues LOGIN / LOGOUT events like shadPS4's user manager. (The local players are from LittleBigPlanet 3 PC, merge step I1.) */
#define MAX_LOCAL_USERS 4
static int logged_in_mask=1; /* bit n-1: user n */
static int32_t user_events[16][2]={{0,USER_ID}}; /* {type 0 LOGIN / 1 LOGOUT, user} */
static int user_event_head, user_event_tail=1;
void runtime_user_login(int32_t user, int login) {
    if (user<2 || user>MAX_LOCAL_USERS) return;
    pthread_mutex_lock(&lock);
    const int bit=1<<(user-1);
    if (!!(logged_in_mask&bit)!=!!login && (user_event_tail+1)%16!=user_event_head) {
        logged_in_mask=login ? logged_in_mask|bit : logged_in_mask&~bit;
        user_events[user_event_tail][0]=login ? 0 : 1; user_events[user_event_tail][1]=user;
        user_event_tail=(user_event_tail+1)%16;
    }
    pthread_mutex_unlock(&lock);
}
static ABI int32_t user_initialize(const void *params) { (void)params; note("UserService initialized (user 1 logged in)"); return 0; }
static ABI int32_t user_terminate(void) { return 0; }
static ABI int32_t user_initial(int32_t *id) { if (!id) return USER_INVALID_ARGUMENT; *id=USER_ID; return 0; }
static ABI int32_t user_list(int32_t *ids) {
    if (!ids) return USER_INVALID_ARGUMENT;
    pthread_mutex_lock(&lock);
    int n=0;
    for (int u=1;u<=MAX_LOCAL_USERS;++u) if (logged_in_mask & 1<<(u-1)) ids[n++]=u;
    pthread_mutex_unlock(&lock);
    while (n<4) ids[n++]=-1;
    return 0;
}
/* The player's name: the launcher's (BB_USER_NAME, the online name), else the shadNet account's. */
static const char *player_name(void) {
    const char *name=getenv("BB_USER_NAME");
    if (name && *name) return name;
    name=getenv("BB_SHADNET_NPID");
    return name && *name ? name : "Player";
}
static ABI int32_t user_name(int32_t id,char *name,uint64_t size) {
    if (id<1 || id>MAX_LOCAL_USERS || !name) return USER_INVALID_ARGUMENT;
    const char *value=player_name();
    char guest[96];
    if (id!=USER_ID) { /* LBPPC_USER_NAME_<n>, else "<name> (n)" like a PS4 guest */
        char key[32]; snprintf(key,sizeof(key),"LBPPC_USER_NAME_%d",(int)id);
        const char *own=getenv(key);
        if (own && *own) value=own;
        else { snprintf(guest,sizeof(guest),"%s (%d)",value,(int)id); value=guest; }
    }
    if (strlen(value)+1>size) return (int32_t)0x8096000a; /* BUFFER_TOO_SHORT */
    strcpy(name,value); return 0;
}
static ABI int32_t user_event(int32_t *event) {
    if (!event) return USER_INVALID_ARGUMENT;
    pthread_mutex_lock(&lock);
    const int pending=user_event_head!=user_event_tail;
    if (pending) {
        event[0]=user_events[user_event_head][0]; event[1]=user_events[user_event_head][1];
        user_event_head=(user_event_head+1)%16;
    }
    pthread_mutex_unlock(&lock);
    if (!pending) return USER_NO_EVENT;
    if (event[1]!=USER_ID) printf("Runtime: UserService event %s user %d\n",event[0] ? "LOGOUT" : "LOGIN",(int)event[1]);
    return 0;
}

/* ---- SystemService ---- */
static int language(void) { const char *v=getenv("BB_LANGUAGE"); return v ? atoi(v) : 1; }
static ABI int32_t system_param(int32_t id,int32_t *value) {
    if (!value) return SYSTEM_PARAMETER;
    switch (id) {
    case 1: *value=language(); break;           /* language (1 = English US, 8 = Russian) */
    case 2: *value=1; break;                    /* date format DD/MM/YYYY */
    case 3: *value=1; break;                    /* 24-hour clock */
#ifdef _WIN32
    case 4: *value=(int32_t)(compat_utc_offset(time(NULL))/60); break;
#else
    case 4: { time_t now=time(NULL); struct tm t; localtime_r(&now,&t); *value=(int32_t)(t.tm_gmtoff/60); break; }
#endif
    case 5: *value=0; break;                    /* summer time */
    case 7: *value=0; break;                    /* parental level off */
    case 1000: *value=1; break;                 /* enter button = cross */
    default: fprintf(stderr,"STOP: unsupported system parameter %d\n",id); exit(21);
    }
    return 0;
}
/* System events for the game (SceSystemServiceEvent: an s32 type and 8192 bytes of parameters): the online
 * code's (bbnet_glue.cpp: an accepted invitation), taken in order by sceSystemServiceReceiveEvent. */
enum { SYSTEM_EVENT_SIZE=4+8192, SYSTEM_EVENT_MAX=8 };
static unsigned char system_events[SYSTEM_EVENT_MAX][SYSTEM_EVENT_SIZE];
static int system_event_count;
static pthread_mutex_t system_event_lock=PTHREAD_MUTEX_INITIALIZER;
void runtime_system_event_push(const void *event, uint64_t size) {
    pthread_mutex_lock(&system_event_lock);
    if (system_event_count<SYSTEM_EVENT_MAX) {
        unsigned char *slot=system_events[system_event_count++];
        memset(slot,0,SYSTEM_EVENT_SIZE);
        memcpy(slot,event,size<SYSTEM_EVENT_SIZE ? size : SYSTEM_EVENT_SIZE);
        int32_t type; memcpy(&type,slot,4);
        printf("SystemService: event %#x for the game\n",(unsigned)type);
    }
    pthread_mutex_unlock(&system_event_lock);
}
static ABI int32_t system_status(unsigned char *status) {
    if (!status) return SYSTEM_PARAMETER;
    memset(status,0,12); /* no overlay, foreground, normal CPU mode */
    pthread_mutex_lock(&system_event_lock);
    int32_t pending=system_event_count;
    pthread_mutex_unlock(&system_event_lock);
    memcpy(status,&pending,4); /* event_num */
    return 0;
}
static ABI int32_t system_event(void *event) {
    if (!event) return SYSTEM_PARAMETER;
    pthread_mutex_lock(&system_event_lock);
    const int had=system_event_count;
    if (had) {
        memcpy(event,system_events[0],SYSTEM_EVENT_SIZE);
        memmove(system_events[0],system_events[1],(size_t)(system_event_count-1)*SYSTEM_EVENT_SIZE);
        --system_event_count;
    }
    pthread_mutex_unlock(&system_event_lock);
    return had ? 0 : SYSTEM_NO_EVENT;
}
static ABI int32_t hide_splash(void) { note("SystemService: splash screen hidden"); return 0; }
static ABI int32_t launch_browser(const char *url, intptr_t options) {
    (void)url; (void)options;
    note("SystemService: web browser request ignored (offline)");
    return 0;
}

/* ---- NetCtl / Net / Http / Ssl: no network ---- */
static int32_t net_errno;
static ABI int32_t net_init(void) { return 0; }
static ABI int32_t net_term(void) { return 0; }
static ABI int32_t *net_errno_loc(void) { return &net_errno; }
static ABI int32_t net_pool_create(const char *name,int size,int flags) { (void)name; (void)size; (void)flags; return new_id(); }
static ABI int32_t net_pool_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_unreachable(void) { net_errno=51; return NET_ENETUNREACH; }
static ABI int32_t net_epoll_create(const char *name,int flags) { (void)name; (void)flags; return new_id(); }
static ABI int32_t net_epoll_destroy(int id) { runtime_epoll_destroyed(id); return 0; }
static ABI int32_t net_resolver_create(const char *name,int pool,int flags) { (void)name; (void)pool; (void)flags; return new_id(); }
static ABI int32_t net_resolver_destroy(int id) { (void)id; return 0; }
static ABI uint16_t net_htons(uint16_t v) { return htons(v); }
static ABI uint16_t net_ntohs(uint16_t v) { return ntohs(v); }
static ABI uint32_t net_htonl(uint32_t v) { return htonl(v); }
static ABI uint32_t net_ntohl(uint32_t v) { return ntohl(v); }
static ABI int32_t net_pton(int af,const char *src,void *dst) {
    if (af!=2) { net_errno=47; return NET_EINVAL; }
    return inet_pton(AF_INET,src,dst);
}
static ABI const char *net_ntop(int af,const void *src,char *dst,uint32_t size) {
    if (af!=2) { net_errno=47; return NULL; }
    return inet_ntop(AF_INET,src,dst,size);
}
static ABI int32_t netctl_state(int32_t *state) { if (!state) return NET_CTL_INVALID_ADDR; *state=0; return 0; }
static ABI int32_t netctl_info(int code,void *info) { (void)code; (void)info; return NET_CTL_NOT_CONNECTED; }
/* The registered callback hears once, at its next check, that the cable is unplugged: games that wait
 * for it (LittleBigPlanet 3) go on offline instead of "connecting" for ever. */
typedef void (ABI *NetCtlCallback)(int event,void *arg);
static struct { NetCtlCallback fn; void *arg; int told; } netctl_cb;
enum { NET_CTL_EVENT_DISCONNECTED=1 };
static ABI int32_t netctl_register_cb(NetCtlCallback cb,void *arg,int32_t *cid) {
    if (!cid) return NET_CTL_INVALID_ADDR;
    netctl_cb.fn=cb; netctl_cb.arg=arg; netctl_cb.told=0;
    *cid=new_id(); return 0;
}
static ABI int32_t netctl_check(void) {
    if (netctl_cb.fn && !netctl_cb.told) { netctl_cb.told=1; netctl_cb.fn(NET_CTL_EVENT_DISCONNECTED,netctl_cb.arg); }
    return 0;
}
static ABI int32_t netctl_unregister(int cid) { (void)cid; return 0; }
static ABI int32_t netctl_nat(uint32_t *info) {
    if (!info) return NET_CTL_INVALID_ADDR;
    info[1]=0; info[2]=3; info[3]=0; /* stun failed, NAT type 3, no mapped address */
    return 0;
}
static ABI int32_t lib_init_id(void) { return new_id(); }
static ABI int32_t ok_void(void) { return 0; }
static ABI int32_t http_fail(void) { return HTTP_NETWORK; }
/* Objects are created so setup code proceeds; any transfer fails as unplugged. */
static ABI int32_t http_object(void) { return new_id(); }
static ABI int32_t http_epoll(int32_t ctx,void **handle) {
    (void)ctx;
    if (!handle) return (int32_t)0x80431077; /* HTTP INVALID_VALUE */
    *handle=(void *)(uintptr_t)(0x100+new_id()); return 0;
}
static ABI int32_t http_wait(void *handle,void *events,int32_t max,int64_t timeout) {
    (void)handle; (void)events; (void)max;
#ifdef _WIN32
    if (timeout>0) compat_sleep_ns((uint64_t)timeout*1000);
#else
    if (timeout>0) { struct timespec t={timeout/1000000,(timeout%1000000)*1000}; nanosleep(&t,NULL); }
#endif
    return 0; /* no events: nothing is in flight */
}

/* ---- NP (PSN): signed out ---- */
static ABI int32_t np_state(int32_t user,int32_t *state) {
    if (!state) return NP_INVALID_ARGUMENT;
    (void)user; *state=1; /* SIGNED_OUT */
    return 0;
}
static ABI int32_t np_signed_out(void) { return NP_SIGNED_OUT; }
static ABI int32_t np_register(void *cb,void *arg) { (void)cb; (void)arg; return new_id(); }
/* PSN state: the callback hears once, at the next sceNpCheckCallback, that user 1 is signed out. */
typedef void (ABI *NpStateCallback)(int32_t user,int32_t state,const void *np_id,void *arg);
static struct { NpStateCallback fn; void *arg; int told; } np_cb;
static const unsigned char no_np_id[36];
enum { NP_STATE_SIGNED_OUT=1 };
static ABI int32_t np_register_state(NpStateCallback cb,void *arg) {
    np_cb.fn=cb; np_cb.arg=arg; np_cb.told=0;
    return new_id();
}
static ABI int32_t np_check_callback(void) {
    if (np_cb.fn && !np_cb.told) { np_cb.told=1; np_cb.fn(USER_ID,NP_STATE_SIGNED_OUT,no_np_id,np_cb.arg); }
    return 0;
}
static ABI void np_register_void(void *cb,void *arg) { (void)cb; (void)arg; }
static ABI int32_t np_request(const void *param) { (void)param; return new_id(); }
static ABI int32_t np_request_ctx(int32_t ctx,const void *param) { (void)ctx; (void)param; return new_id(); }
static ABI int32_t np_poll(int32_t request,int32_t *result) { (void)request; if (result) *result=NP_SIGNED_OUT; return 0; }
static ABI int32_t np_compare(const void *a,const void *b) {
    if (!a || !b) return NP_INVALID_ARGUMENT;
    return memcmp(a,b,16) ? (int32_t)0x80550609 : 0; /* NP_UTIL NOT_MATCH */
}

/* ---- Voice chat: ports exist, carry no audio ---- */
static ABI int32_t voice_port(void *param,uint32_t *port) { (void)param; if (!port) return (int32_t)0x8029000b; *port=(uint32_t)new_id(); return 0; }
static ABI int32_t voice_read(uint32_t port,void *data,uint32_t *size) { (void)port; (void)data; if (size) *size=0; return 0; }
static ABI int32_t voice_write(uint32_t port,const void *data,uint32_t *size) { (void)port; (void)data; (void)size; return 0; }
static ABI int32_t voice_info(uint32_t port,uint32_t *info) {
    (void)port;
    if (!info) return (int32_t)0x8029000b;
    memset(info,0,40); /* type, state=unconnected, no bytes available */
    return 0;
}

/* ---- Common dialogs: nothing is displayed; an opened dialog finishes. ---- */
typedef struct { const char *name; int initialized, status; } Dialog;
static Dialog dialogs[]={{"CommonDialog",0,0},{"MsgDialog",0,0},{"SaveDataDialog",0,0},
                         {"NpProfileDialog",0,0},{"NpCommerceDialog",0,0},{"ImeDialog",0,0}};
static int common_initialized;
static ABI int32_t common_init(void) { common_initialized=1; return 0; }
static int32_t dialog_init(int i) {
    if (dialogs[i].initialized) return (int32_t)0x80B80004;
    dialogs[i].initialized=1; dialogs[i].status=1; return 0;
}
static int32_t dialog_open(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s opened; completed immediately (no dialog UI yet)\n",dialogs[i].name);
    dialogs[i].status=3; return 0;
}
static int32_t dialog_status(int i) { return dialogs[i].status; }
static int32_t dialog_term(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    dialogs[i].initialized=0; dialogs[i].status=0; return 0;
}
#define DIALOG(tag,i) \
    static ABI int32_t tag##_init(void) { return dialog_init(i); } \
    static ABI int32_t tag##_open(const void *p) { (void)p; return dialog_open(i); } \
    static ABI int32_t tag##_status(void) { return dialog_status(i); } \
    static ABI int32_t tag##_term(void) { return dialog_term(i); }
DIALOG(profile,3) DIALOG(commerce,4)

/* ---- SaveDataDialog (merge M-R8; LittleBigPlanet 3 PC runtime_services.c): the save list with pictures ----
 * Off by default (lbppc.ini save_chooser via the menu, LBPPC_SAVE_CHOOSER=1 for a session): the dialog finishes at
 * once, as before. On: a list (mode 1) is shown in the overlay with each save's title, subtitle, date and icon0.png;
 * the player's choice names the save in sceSaveDataDialogGetResult (runtime_extra.c asks runtime_save_dialog_result).
 * OrbisSaveDataDialogParam: BaseParam (48), size, mode @52, dispType @56, items @72, userData @112. SaveDialogItems:
 * userId @0, titleId @8, dirName @16 (32-byte names), dirNameNum @24, newItem @32. */
#define SAVE_MODE_LIST 1
#define SAVE_MODE_PROGRESS_BAR 5
#define SAVE_RESULT_CANCELED 1
static struct {
    uint32_t mode, result;
    void *user_data;
    char dirs[32][32];
    int dir_count, has_new, choosing, chooser;
} save_dialog;
static char save_labels[33][200], save_icons[33][720];
static int save_chooser_on(void) {
    const char *env=getenv("LBPPC_SAVE_CHOOSER");
    if (env && *env) return env[0]=='1';
    return lbp3gpu_save_chooser();
}
static void save_label(char *out, size_t size, const char *dir) {
    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    if (runtime_savedata_param(USER_ID,dir,param)) { snprintf(out,size,"%s",dir); return; }
    int64_t mtime; memcpy(&mtime,param+1288,8);
    time_t t=(time_t)mtime; struct tm tm;
#ifdef _WIN32
    localtime_s(&tm,&t);
#else
    localtime_r(&t,&tm);
#endif
    char when[32]; strftime(when,sizeof(when),"%Y-%m-%d %H:%M",&tm);
    const char *title=(const char *)param, *subtitle=(const char *)param+128;
    /* Title, subtitle and date on their own lines, beside the save's picture. */
    snprintf(out,size,"%.60s\n%.60s%s%s",title[0] ? title : dir,subtitle,subtitle[0] ? "\n" : "",when);
}
static ABI int32_t save_init(void) { return dialog_init(2); }
static ABI int32_t save_term(void) { save_dialog.choosing=0; return dialog_term(2); }
static ABI int32_t save_open(const unsigned char *p) {
    memset(&save_dialog,0,sizeof(save_dialog));
    if (p && dialogs[2].initialized) {
        uint32_t mode; memcpy(&mode,p+52,4);
        if (mode==SAVE_MODE_PROGRESS_BAR) {
            /* Ticket #145: the game opens the progress bar, waits for it to be RUNNING, does the copy (profile
             * backup, import), then closes it. Finishing it at once made the game open it again forever. */
            printf("Runtime: SaveDataDialog progress bar opened; running until the game closes it\n");
            dialogs[2].status=2;
            return 0;
        }
    }
    if (!p || !dialogs[2].initialized || !save_chooser_on()) return dialog_open(2);
    memcpy(&save_dialog.mode,p+52,4);
    memcpy(&save_dialog.user_data,p+112,8);
    if (save_dialog.mode!=SAVE_MODE_LIST) return dialog_open(2);
    const unsigned char *items; memcpy(&items,p+72,8);
    if (items) {
        const char *dirs; uint32_t count; const void *new_item;
        memcpy(&dirs,items+16,8); memcpy(&count,items+24,4); memcpy(&new_item,items+32,8);
        for (uint32_t i=0;dirs && i<count && save_dialog.dir_count<32;++i)
            if (dirs[i*32]) memcpy(save_dialog.dirs[save_dialog.dir_count++],dirs+i*32,31);
        save_dialog.has_new=new_item!=NULL;
    }
    const char *labels[33], *icons[33]; int n=0;
    if (save_dialog.has_new) { snprintf(save_labels[n],sizeof(save_labels[n]),"New save"); labels[n]=save_labels[n]; icons[n]=NULL; ++n; }
    for (int i=0;i<save_dialog.dir_count;++i) {
        save_label(save_labels[n],sizeof(save_labels[n]),save_dialog.dirs[i]); labels[n]=save_labels[n];
        icons[n]=runtime_savedata_icon(USER_ID,save_dialog.dirs[i],save_icons[n],sizeof(save_icons[n])) ? NULL : save_icons[n];
        ++n;
    }
    uint32_t type; memcpy(&type,p+56,4);
    const char *title=type==1 ? "Save game" : type==2 ? "Load game" : "Delete save";
    if (!n || !lbp3gpu_choice_begin(title,labels,icons,n,0)) {
        printf("Runtime: SaveDataDialog list (%s): %s; the dialog finishes as without the list\n",title,
               n ? "no overlay" : "no saves");
        memset(&save_dialog,0,sizeof(save_dialog));
        return dialog_open(2);
    }
    printf("Runtime: SaveDataDialog list (%s): %d entries shown\n",title,n);
    save_dialog.choosing=1;
    save_dialog.chooser=1;
    dialogs[2].status=2; /* running until the player chooses */
    return 0;
}
static ABI int32_t save_status(void) {
    if (save_dialog.choosing) {
        const int choice=lbp3gpu_choice_poll();
        if (choice!=-1) {
            save_dialog.choosing=0;
            dialogs[2].status=3;
            if (choice<0) save_dialog.result=SAVE_RESULT_CANCELED;
            else {
                const int dir=choice-save_dialog.has_new;
                /* The chosen save goes first; the new item has no name. */
                if (dir>=0 && dir<save_dialog.dir_count) memcpy(save_dialog.dirs[0],save_dialog.dirs[dir],32);
                else save_dialog.dirs[0][0]=0;
                save_dialog.dir_count=dir>=0 || save_dialog.dir_count ? 1 : 0;
            }
            printf("Runtime: SaveDataDialog list: %s%s\n",choice<0 ? "cancelled" : "chose ",
                   choice<0 ? "" : save_dialog.dirs[0][0] ? save_dialog.dirs[0] : "new save");
        }
    }
    return dialog_status(2);
}
/* sceSaveDataDialogClose (runtime_extra.c): a running progress bar finishes. The list (running while the player
 * chooses) is left to the player. */
void runtime_save_dialog_close(void) {
    if (dialogs[2].initialized && dialogs[2].status==2 && !save_dialog.choosing) dialogs[2].status=3;
}
/* sceSaveDataDialogGetResult (runtime_extra.c): 1 when the list answered (OrbisSaveDataDialogResult: mode, result,
 * buttonId, dirName* @16, param* @24, userData @32), 0 when the dialog finished without it (LBPPC's answer). */
int runtime_save_dialog_result(unsigned char *out) {
    if (!out || !save_dialog.chooser || save_dialog.choosing) return 0;
    const uint32_t button=save_dialog.result ? 0 : 1;
    memcpy(out,&save_dialog.mode,4);
    memcpy(out+4,&save_dialog.result,4);
    memcpy(out+8,&button,4);
    char *dir; unsigned char *param;
    memcpy(&dir,out+16,8); memcpy(&param,out+24,8);
    const char *name=save_dialog.dir_count && !save_dialog.result ? save_dialog.dirs[0] : "";
    if (dir) { memset(dir,0,32); memcpy(dir,name,strnlen(name,31)); }
    if (param && name[0]) runtime_savedata_param(USER_ID,name,param);
    memcpy(out+32,&save_dialog.user_data,8);
    return 1;
}
/* MsgDialog: what the game wanted to tell the player, in the log (no dialog is drawn yet). OrbisMsgDialogParam:
 * a 48-byte base, size, mode (1 a message, 2 a progress bar, 3 a system message), and pointers to the
 * message's, the bar's and the system message's parameters (their text at +8; the system message's type at 0). */
static ABI int32_t msg_init(void) { return dialog_init(1); }
static ABI int32_t msg_status(void) { return dialog_status(1); }
static ABI int32_t msg_term(void) { return dialog_term(1); }
static ABI int32_t msg_open(const unsigned char *param) {
    if (param) {
        uint32_t mode; memcpy(&mode,param+56,4);
        const unsigned char *user, *bar, *sys;
        memcpy(&user,param+64,8); memcpy(&bar,param+72,8); memcpy(&sys,param+80,8);
        const char *text=NULL;
        if (mode==1 && user) memcpy(&text,user+8,8);
        if (mode==2 && bar) memcpy(&text,bar+8,8);
        if (mode==3 && sys) { int32_t type; memcpy(&type,sys,4); printf("Runtime: MsgDialog: system message %d\n",type); }
        else printf("Runtime: MsgDialog: \"%.300s\"\n",text ? text : "");
    }
    return dialog_open(1);
}
static ABI int32_t profile_result(void *result) { if (result) memset(result,0,4); return 0; }
/* ImeDialog: the on-screen keyboard over the game (gpu/shim/osk_overlay.h, rexyness/LBPPC#11), typed on with the
 * typing player's controller, the mouse or the PC keyboard. OrbisImeDialogParam: user, type, languages(8), enter
 * label, method, filter, option, max length, char16 buffer, position, alignment, placeholder, title. Neither the
 * starting text nor the answer is ever logged (the starting text is often the player's own): the field, who types,
 * and the answer's length. */
typedef struct {
    int32_t user; uint32_t type; uint64_t languages; uint32_t enter_label, input_method;
    void *filter; uint32_t option, max_length; uint16_t *buffer;
    float x, y; uint32_t halign, valign; const uint16_t *placeholder, *title; int8_t reserved[16];
} ImeParam;
static struct { int running, finished, end_status; uint16_t *buffer; uint32_t max_length; uint64_t keyboard; } ime;
enum { IME_OPTION_MULTILINE=0x1, IME_OPTION_PASSWORD=0x4 }; /* SceImeDialogOption, as lbp3-recompiled reads it */
enum { IME_END_OK=0, IME_END_CANCELLED=1, IME_END_ABORTED=2 };  /* SceImeDialogEndStatus */
static size_t utf16_to_utf8(const uint16_t *in, size_t limit, char *out, size_t size) {
    size_t n=0;
    for (size_t i=0; in && i<limit && in[i] && n+4<size; ++i) {
        uint32_t c=in[i];
        if (c>=0xD800 && c<0xDC00 && i+1<limit && in[i+1]>=0xDC00 && in[i+1]<0xE000) { c=0x10000+((c-0xD800)<<10)+(in[i+1]-0xDC00); ++i; }
        if (c<0x80) out[n++]=(char)c;
        else if (c<0x800) { out[n++]=(char)(0xC0|c>>6); out[n++]=(char)(0x80|(c&63)); }
        else if (c<0x10000) { out[n++]=(char)(0xE0|c>>12); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
        else { out[n++]=(char)(0xF0|c>>18); out[n++]=(char)(0x80|((c>>12)&63)); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
    }
    out[n]=0; return n;
}
static void utf8_to_utf16(const char *in, uint16_t *out, uint32_t max) {
    uint32_t n=0;
    for (const unsigned char *p=(const unsigned char *)in; *p && n<max;) {
        uint32_t c; int extra;
        if (*p<0x80) { c=*p; extra=0; } else if ((*p&0xE0)==0xC0) { c=*p&31; extra=1; }
        else if ((*p&0xF0)==0xE0) { c=*p&15; extra=2; } else { c=*p&7; extra=3; }
        ++p;
        for (int k=0;k<extra && (*p&0xC0)==0x80;++k) c=(c<<6)|(*p++&63);
        if (c>=0x10000) { if (n+2>max) break; c-=0x10000; out[n++]=(uint16_t)(0xD800+(c>>10)); out[n++]=(uint16_t)(0xDC00+(c&1023)); }
        else out[n++]=(uint16_t)c;
    }
    out[n<max ? n : max]=0;
}
/* The dialog ends: the close line (never the text). LBPPC_OSK_EXPECT=<text> (the scripted in-game check): whether a
 * confirmed answer is that text, and nothing more. */
static void ime_complete(int end_status, uint32_t length) {
    ime.end_status=end_status; ime.finished=1; ime.running=0; ime.keyboard=0;
    if (end_status!=IME_END_OK) {
        printf("Runtime: ImeDialog %s\n",end_status==IME_END_ABORTED ? "aborted by the game" : "cancelled");
        return;
    }
    const char *expect=getenv("LBPPC_OSK_EXPECT");
    char match[48]="";
    if (expect) {
        uint16_t want[2049];
        utf8_to_utf16(expect,want,2048);
        int same=1;
        for (uint32_t i=0;i<=length && same;++i) same=(i<length ? ime.buffer[i] : 0)==want[i];
        snprintf(match,sizeof(match),", matches LBPPC_OSK_EXPECT: %s",same ? "yes" : "no");
    }
    printf("Runtime: ImeDialog confirmed, %u characters%s\n",(unsigned)length,match);
}
int runtime_pad_typing_player(int32_t user); /* runtime_pad.c */
static ABI int32_t ime_init(const ImeParam *param, const void *extended) {
    (void)extended;
    if (!param || !param->buffer || !param->max_length) return (int32_t)0x80BC0004; /* IME INVALID_ADDRESS */
    if (ime.running) return (int32_t)0x80BC0003;                                  /* BUSY */
    memset(&ime,0,sizeof(ime));
    ime.buffer=param->buffer; ime.max_length=param->max_length; ime.running=1;
    char title[256];
    utf16_to_utf8(param->title,128,title,sizeof(title));
    const int player=runtime_pad_typing_player(param->user);
    printf("Runtime: ImeDialog opened: \"%s\", user %d (player %d types), up to %u, type %u, options 0x%x\n",title,
           (int)param->user,player+1,(unsigned)param->max_length,(unsigned)param->type,(unsigned)param->option);
    const char *preset=getenv("BB_IME_TEXT"); /* tests: answered at once, nothing shown */
    if (preset) {
        utf8_to_utf16(preset,ime.buffer,ime.max_length);
        uint32_t n=0;
        while (n<ime.max_length && ime.buffer[n]) ++n;
        ime_complete(IME_END_OK,n);
        return 0;
    }
    /* An empty field opens with whatever the game passed in (often nothing). */
    const BbKeyboardRequest request={param->title,param->buffer,param->placeholder,param->max_length,param->enter_label,
                                     player,(param->option & IME_OPTION_MULTILINE)!=0,
                                     (param->option & IME_OPTION_PASSWORD)!=0};
    ime.keyboard=bbgpu_keyboard_show(&request);
    if (!ime.keyboard) {
        printf("Runtime: ImeDialog: no game window to show the keyboard on\n");
        ime_complete(IME_END_CANCELLED,0);
    }
    return 0;
}
static ABI int32_t ime_status(void) {
    if (ime.running) {
        uint32_t length=0;
        const int state=bbgpu_keyboard_poll(ime.keyboard,ime.buffer,ime.max_length,&length);
        if (state) ime_complete(state==1 ? IME_END_OK : IME_END_CANCELLED,length);
    }
    return ime.running ? 1 : ime.finished ? 2 : 0; /* Running / Finished / None */
}
static ABI int32_t ime_result(uint32_t *result) {
    if (!ime.finished) return (int32_t)0x80BC0101; /* DIALOG NOT_FINISHED */
    if (result) *result=(uint32_t)ime.end_status;
    return 0;
}
static ABI int32_t ime_abort(void) {
    if (ime.running) {
        bbgpu_keyboard_close(ime.keyboard);
        ime_complete(IME_END_ABORTED,0);
    }
    return 0;
}
static ABI int32_t ime_term(void) {
    if (ime.running) bbgpu_keyboard_close(ime.keyboard);
    memset(&ime,0,sizeof(ime));
    return 0;
}

/* ---- Trophies: src/runtime_trophies.c (LittleBigPlanet 3 PC's, merge step X2; still on <user>/trophies.log) ---- */

/* ---- PlayGo: fully installed package ---- */
static int playgo_handle, playgo_chunks=-1;
static ABI int32_t playgo_init(const void *params) {
    (void)params;
    int fd=(int)runtime_file_open("/app0/sce_sys/playgo-chunk.dat",0,0);
    unsigned char header[12];
    playgo_chunks=1;
    if (fd>=0) {
        if (runtime_file_read(fd,header,sizeof(header))==sizeof(header)) playgo_chunks=header[10]|header[11]<<8;
        runtime_file_close(fd);
    }
    printf("Runtime: PlayGo initialized; %d chunks, all installed locally\n",playgo_chunks);
    return 0;
}
static ABI int32_t playgo_open(int32_t *handle,const void *param) {
    (void)param;
    if (!handle) return PLAYGO_BAD_POINTER;
    playgo_handle=1; *handle=1; return 0;
}
static ABI int32_t playgo_chunk_ids(int32_t handle,uint16_t *ids,uint32_t count,uint32_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!out) return PLAYGO_BAD_POINTER;
    if (ids && !count) return PLAYGO_BAD_SIZE;
    if (!ids) { *out=(uint32_t)playgo_chunks; return 0; }
    uint32_t n=count<(uint32_t)playgo_chunks ? count : (uint32_t)playgo_chunks;
    for (uint32_t i=0;i<n;++i) ids[i]=(uint16_t)i;
    *out=n; return 0;
}
static ABI int32_t playgo_locus(int32_t handle,const uint16_t *ids,uint32_t count,int8_t *loci) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !loci) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) {
        if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
        loci[i]=3; /* LocalFast */
    }
    return 0;
}
static ABI int32_t playgo_speed(int32_t handle,int32_t speed) { (void)speed; return handle==playgo_handle && handle ? 0 : PLAYGO_BAD_HANDLE; }

/* ---- DiscMap: the game is fully installed, no disc bitmap exists ---- */
#define DISC_MAP_NO_BITMAP ((int32_t)0x81100004)
static ABI int32_t discmap_on_hdd(const char *path,int64_t offset,int64_t size,int32_t *result) {
    (void)path; (void)offset; (void)size; (void)result; return DISC_MAP_NO_BITMAP;
}
static ABI int32_t discmap_8a82(const char *path,int64_t offset,int64_t size,int32_t *flags,int32_t *r1,int32_t *r2) {
    (void)path; (void)offset; (void)size; (void)flags; (void)r1; (void)r2; return DISC_MAP_NO_BITMAP;
}

/* ---- Devices that are absent: mouse, microphone, voice chat ---- */
/* A mouse port opens but never reports a connected device. */
static ABI int32_t mouse_open(int32_t user,int32_t type,int32_t index,const void *param) { (void)user; (void)type; (void)index; (void)param; return new_id(); }
static ABI int32_t mouse_read(int32_t handle,unsigned char *data,int32_t count) {
    (void)handle;
    if (!data || count<1) return (int32_t)0x80DF0001;
    memset(data,0,40); return 1; /* timestamp 0, connected=false */
}
static ABI int32_t mouse_close(int32_t handle) { (void)handle; return 0; }
static ABI int32_t audio_in_open(void) { return AUDIO_IN_NOT_OPENED; }


static const RuntimeExport exports[]={
    {"sceUserServiceInitialize",user_initialize}, {"sceUserServiceTerminate",user_terminate},
    {"sceUserServiceGetInitialUser",user_initial}, {"sceUserServiceGetLoginUserIdList",user_list},
    {"sceUserServiceGetUserName",user_name}, {"sceUserServiceGetEvent",user_event},
    {"sceSystemServiceParamGetInt",system_param}, {"sceSystemServiceGetStatus",system_status},
    {"sceSystemServiceReceiveEvent",system_event}, {"sceSystemServiceHideSplashScreen",hide_splash},
    {"sceSystemServiceLaunchWebBrowser",launch_browser},
    {"sceNetInit",net_init}, {"sceNetTerm",net_term}, {"sceNetErrnoLoc",net_errno_loc},
    {"sceNetPoolCreate",net_pool_create}, {"sceNetPoolDestroy",net_pool_destroy},
    {"sceNetEpollCreate",net_epoll_create}, {"sceNetEpollDestroy",net_epoll_destroy},
    {"sceNetResolverCreate",net_resolver_create}, {"sceNetResolverDestroy",net_resolver_destroy},
    {"sceNetHtons",net_htons}, {"sceNetNtohs",net_ntohs}, {"sceNetHtonl",net_htonl}, {"sceNetNtohl",net_ntohl},
    {"sceNetInetPton",net_pton}, {"sceNetInetNtop",net_ntop},
    {"sceNetSocket",net_unreachable}, {"sceNetConnect",net_unreachable}, {"sceNetBind",net_unreachable},
    {"sceNetListen",net_unreachable}, {"sceNetAccept",net_unreachable}, {"sceNetSend",net_unreachable},
    {"sceNetSendto",net_unreachable}, {"sceNetRecv",net_unreachable}, {"sceNetRecvfrom",net_unreachable},
    {"sceNetGetsockopt",net_unreachable},
    {"sceNetGetsockname",net_unreachable}, {"sceNetShutdown",net_unreachable},
    {"sceNetSocketAbort",net_unreachable},
    {"sceNetEpollAbort",net_unreachable}, /* sockets, options and epoll waits: runtime_extra.c */
    {"sceNetResolverStartNtoa",net_unreachable}, {"sceNetResolverStartAton",net_unreachable},
    {"sceNetCtlGetState",netctl_state}, {"sceNetCtlGetInfo",netctl_info},
    {"sceNetCtlRegisterCallback",netctl_register_cb}, {"sceNetCtlCheckCallback",netctl_check},
    {"sceNetCtlUnregisterCallback",netctl_unregister}, {"sceNetCtlGetNatInfo",netctl_nat},
    {"sceSslInit",lib_init_id}, {"sceSslTerm",ok_void},
    {"sceHttpInit",lib_init_id}, {"sceHttpTerm",ok_void},
    {"sceHttpCreateTemplate",http_object}, {"sceHttpDeleteTemplate",ok_void},
    {"sceHttpCreateConnectionWithURL",http_object}, {"sceHttpCreateRequestWithURL",http_object},
    {"sceHttpSendRequest",http_fail}, {"sceHttpCreateEpoll",http_epoll},
    {"sceHttpSetNonblock",ok_void}, {"sceHttpSetConnectTimeOut",ok_void},
    {"sceHttpsEnableOption",ok_void}, {"sceHttpsDisableOption",ok_void},
    {"sceHttpAddRequestHeader",ok_void}, {"sceHttpSetRequestContentLength",ok_void},
    {"sceHttpDeleteConnection",ok_void}, {"sceHttpDeleteRequest",ok_void},
    {"sceHttpAbortWaitRequest",ok_void}, {"sceHttpDestroyEpoll",ok_void},
    {"sceHttpSetEpoll",ok_void}, {"sceHttpUnsetEpoll",ok_void}, {"sceHttpWaitRequest",http_wait},
    {"sceHttpGetStatusCode",http_fail}, {"sceHttpGetResponseContentLength",http_fail},
    {"sceHttpReadData",http_fail},
    {"sceNpGetState",np_state}, {"sceNpGetOnlineId",np_signed_out}, {"sceNpGetNpId",np_signed_out},
    {"sceNpRegisterStateCallback",np_register_state}, {"sceNpUnregisterStateCallback",ok_void},
    {"sceNpRegisterGamePresenceCallback",np_register_void}, {"sceNpRegisterPlusEventCallback",np_register},
    {"sceNpUnregisterPlusEventCallback",ok_void}, {"sceNpCheckCallback",np_check_callback},
    {"sceNpSetNpTitleId",ok_void}, {"sceNpNotifyPlusFeature",ok_void}, {"sceNpSetContentRestriction",ok_void},
    {"sceNpCreateAsyncRequest",np_request}, {"sceNpDeleteRequest",ok_void}, {"sceNpAbortRequest",ok_void},
    {"sceNpPollAsync",np_poll}, {"sceNpCheckNpAvailability",np_signed_out},
    {"sceNpGetParentalControlInfo",np_signed_out}, {"sceNpCheckPlus",np_signed_out},
    {"sceNpGetGamePresenceStatus",np_signed_out},
    {"sceNpCmpNpId",np_compare}, {"sceNpCmpOnlineId",np_compare},
    {"sceNpAuthCreateAsyncRequest",np_request}, {"sceNpAuthDeleteRequest",ok_void},
    {"sceNpAuthPollAsync",np_poll}, {"sceNpAuthGetAuthorizationCode",np_signed_out},
    {"sceNpLookupCreateTitleCtx",np_request}, {"sceNpLookupDeleteTitleCtx",ok_void},
    {"sceNpLookupCreateAsyncRequest",np_request_ctx}, {"sceNpLookupDeleteRequest",ok_void},
    {"sceNpLookupAbortRequest",ok_void}, {"sceNpLookupPollAsync",np_poll}, {"sceNpLookupNpId",np_signed_out},
    {"sceNpScoreCreateNpTitleCtx",np_request_ctx}, {"sceNpScoreDeleteNpTitleCtx",ok_void},
    {"sceNpScoreCreateRequest",np_request}, {"sceNpScoreDeleteRequest",ok_void}, {"sceNpScoreAbortRequest",ok_void},
    {"sceNpWebApiInitialize",lib_init_id}, {"sceNpWebApiTerminate",ok_void},
    {"sceNpWebApiCreateContext",np_signed_out},
    {"sceNpWebApiCreateRequest",np_signed_out}, {"sceNpWebApiSendRequest",np_signed_out},
    {"sceNpWebApiDeleteRequest",ok_void}, {"sceNpWebApiAbortRequest",ok_void},
    {"sceNpWebApiDeleteContext",ok_void}, {"sceNpWebApiReadData",np_signed_out},
    {"sceNpWebApiGetHttpStatusCode",np_signed_out}, {"sceNpWebApiGetHttpResponseHeaderValue",np_signed_out},
    {"sceNpWebApiGetHttpResponseHeaderValueLength",np_signed_out},
    {"sceNpWebApiCreatePushEventFilter",np_signed_out}, {"sceNpWebApiDeletePushEventFilter",ok_void},
    {"sceNpWebApiRegisterPushEventCallback",np_signed_out}, {"sceNpWebApiUnregisterPushEventCallback",ok_void},
    {"sceNpWebApiUtilityParseNpId",np_signed_out},
    {"sceNpMatching2ContextStart",np_signed_out}, {"sceNpMatching2ContextStop",ok_void},
    {"sceNpMatching2DestroyContext",ok_void},
    {"sceNpMatching2RegisterContextCallback",ok_void}, {"sceNpMatching2RegisterLobbyEventCallback",ok_void},
    {"sceNpMatching2RegisterRoomEventCallback",ok_void}, {"sceNpMatching2RegisterSignalingCallback",ok_void},
    {"sceNpMatching2SetDefaultRequestOptParam",ok_void},
    {"sceNpMatching2CreateJoinRoom",np_signed_out}, {"sceNpMatching2JoinRoom",np_signed_out},
    {"sceNpMatching2LeaveRoom",np_signed_out}, {"sceNpMatching2SearchRoom",np_signed_out},
    {"sceNpMatching2GetServerId",np_signed_out}, {"sceNpMatching2GetWorldInfoList",np_signed_out},
    {"sceNpMatching2GetLobbyInfoList",np_signed_out}, {"sceNpMatching2JoinLobby",np_signed_out},
    {"sceNpMatching2LeaveLobby",np_signed_out}, {"sceNpMatching2GrantRoomOwner",np_signed_out},
    {"sceNpMatching2KickoutRoomMember",np_signed_out}, {"sceNpMatching2SetRoomDataExternal",np_signed_out},
    {"sceNpMatching2SetRoomDataInternal",np_signed_out}, {"sceNpMatching2SetRoomMemberDataInternal",np_signed_out},
    {"sceNpMatching2SignalingGetConnectionStatus",np_signed_out}, {"sceNpMatching2SignalingGetPingInfo",np_signed_out},
    {"sceNpSignalingDeleteContext",ok_void}, {"sceNpSignalingActivateConnection",np_signed_out},
    {"sceNpSignalingDeactivateConnection",ok_void}, {"sceNpSignalingGetConnectionStatus",np_signed_out},
    {"sceNpScoreCensorComment",np_signed_out}, {"sceNpScoreSanitizeComment",np_signed_out},
    {"sceNpScoreGetBoardInfo",np_signed_out}, {"sceNpScoreGetGameData",np_signed_out},
    {"sceNpScoreGetRankingByNpIdPcId",np_signed_out}, {"sceNpScoreGetRankingByRange",np_signed_out},
    {"sceNpScoreRecordGameData",np_signed_out}, {"sceNpScoreRecordScore",np_signed_out},
    {"sceNpScoreSetPlayerCharacterId",ok_void},
    {"sceVoiceCreatePort",voice_port}, {"sceVoiceDeletePort",ok_void},
    {"sceVoiceConnectIPortToOPort",ok_void}, {"sceVoiceDisconnectIPortFromOPort",ok_void},
    {"sceVoiceStart",ok_void}, {"sceVoiceStop",ok_void}, {"sceVoiceGetPortInfo",voice_info},
    {"sceVoiceReadFromOPort",voice_read}, {"sceVoiceWriteToIPort",voice_write},
    {"sceAudioInInput",audio_in_open}, {"sceAudioInClose",audio_in_open},
    {"sceNpMatching2Initialize",ok_void}, {"sceNpMatching2Terminate",ok_void},
    {"sceNpMatching2CreateContext",np_signed_out},
    {"sceNpSignalingInitialize",ok_void}, {"sceNpSignalingTerminate",ok_void},
    {"sceNpSignalingCreateContext",np_signed_out},
    {"sceCommonDialogInitialize",common_init},
    {"sceMsgDialogInitialize",msg_init}, {"sceMsgDialogOpen",msg_open},
    {"sceMsgDialogUpdateStatus",msg_status}, {"sceMsgDialogTerminate",msg_term},
    {"sceSaveDataDialogInitialize",save_init}, {"sceSaveDataDialogOpen",save_open},
    {"sceSaveDataDialogUpdateStatus",save_status}, {"sceSaveDataDialogTerminate",save_term},
    {"sceNpProfileDialogInitialize",profile_init}, {"sceNpProfileDialogOpen",profile_open},
    {"sceNpProfileDialogUpdateStatus",profile_status}, {"sceNpProfileDialogTerminate",profile_term},
    {"sceNpProfileDialogGetResult",profile_result},
    {"sceNpCommerceDialogInitialize",commerce_init}, {"sceNpCommerceDialogOpen",commerce_open},
    {"sceNpCommerceDialogUpdateStatus",commerce_status}, {"sceNpCommerceDialogTerminate",commerce_term},
    {"sceImeDialogInit",ime_init}, {"sceImeDialogGetStatus",ime_status}, {"sceImeDialogGetResult",ime_result},
    {"sceImeDialogTerm",ime_term}, {"sceImeDialogAbort",ime_abort},
    {"scePlayGoInitialize",playgo_init}, {"scePlayGoOpen",playgo_open}, {"scePlayGoGetChunkId",playgo_chunk_ids},
    {"scePlayGoGetLocus",playgo_locus}, {"scePlayGoSetInstallSpeed",playgo_speed},
    {"sceMouseInit",ok_void}, {"sceMouseOpen",mouse_open}, {"sceMouseRead",mouse_read}, {"sceMouseClose",mouse_close},
    {"sceAudioInOpen",audio_in_open},
    {"sceDiscMapIsRequestOnHDD",discmap_on_hdd}, {"sceDiscMap_8A828CAEE7EDD5E9",discmap_8a82},
    {"sceVoiceInit",ok_void}, {"sceVoiceEnd",ok_void},
};
/* Co-op (BB_ONLINE=1): network and PSN calls go to the shadNet libraries in bbgpu when they
 * implement them. Trophies, voice and the store/profile dialogs stay here. */
static int online_symbol(const char *symbol) {
    static const char *const online[]={"sceNet","sceNp","sceHttp","sceSsl"};
    static const char *const local[]={"sceNpTrophy","sceNpCommerce","sceNpProfileDialog"};
    int match=0;
    for (size_t i=0;i<sizeof(online)/sizeof(*online);++i)
        if (!strncmp(symbol,online[i],strlen(online[i]))) match=1;
    for (size_t i=0;i<sizeof(local)/sizeof(*local);++i)
        if (!strncmp(symbol,local[i],strlen(local[i]))) match=0;
    return match;
}
uintptr_t runtime_services_resolve(const char *name) {
    const uintptr_t trophy=runtime_trophies_resolve(name); /* local, online too */
    if (trophy) return trophy;
    static int online=-1;
    if (online<0) { const char *v=getenv("BB_ONLINE"); online=v && v[0]=='1'; }
    if (online) {
        const char *symbol=runtime_symbol(name);
        if (symbol && online_symbol(symbol)) {
            uintptr_t address=bbgpu_resolve(name);
            if (address) return address;
            printf("Co-op: %s has no online version; using the offline one\n",symbol);
        }
    }
    return RUNTIME_LOOKUP(exports,name);
}
