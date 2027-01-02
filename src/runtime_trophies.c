/* SPDX-License-Identifier: GPL-2.0-or-later */
/* From LittleBigPlanet 3 PC (src/runtime_services.c, its trophy part), merge step X2. lbppc changes: its own file (our
 * runtime_services.c is the online one); every unlock also goes on <user>/trophies.log ("id unix-time", the launcher's
 * Trophies page reads it, as before the merge); trophies are on (lbp3gpu_trophies_enabled: LBPPC recorded every unlock
 * before, key or not; LBPPC_TROPHIES=0 off); no notice sound (no WAV player here); the in-game notice is drawn when the
 * menu step brings their overlay (lbp3gpu_trophy_notice). Names and grades need the player's trophy key (run.py,
 * scripts/trophies.py; never shipped, never in reports). */
#include "runtime.h"
#include "gpu/lbp3gpu.h"
#include "trophy_info.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define TROPHY_INVALID ((int32_t)0x80551604)
static int new_id(void) {
    static int next = 1;
    return __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
}
/* ---- Trophies: unlocked locally, kept per user, shown by the overlay ----
 * LBP3_TROPHY_DIR (run.py: scripts/trophies.py) holds the trophy pictures and trophies.txt,
 * the decrypted list (names, grades, platinum parent); without the trophy key there is no list
 * and every pictured trophy unlocks without a name or grade. Unlocks are saved in
 * <user>/trophy/<NP comm ID>.txt as "id unix_time" lines. Rules as shadPS4's np_trophy.cpp:
 * a trophy unlocks once, the platinum only by itself when its last trophy unlocks.
 * lbppc: the notice follows "Trophy pop-ups" (trophy_popups_on); LBPPC_TROPHY_POPUP=0|1 fixes it for a session. LBP3_TROPHY_TEST=1 (or =platinum): a sample
 * notice at registration. LBP3_TROPHY_SOUND(_PLATINUM): a WAV the user supplies, played with the notice.
 * PT3-TROPHY: F1 > Trophies (lbp3.ini trophies, lbp3gpu_trophies_enabled; off by default without a
 * trophy key): while off nothing unlocks, is saved, pops up or plays; the game is told it worked. */
#define TROPHY_MAX 128
#define TROPHY_INVALID_CONTEXT ((int32_t)0x80551609)
#define TROPHY_INVALID_HANDLE ((int32_t)0x80551608)
#define TROPHY_INVALID_ID ((int32_t)0x8055160A)
#define TROPHY_ALREADY_UNLOCKED ((int32_t)0x8055160C)
#define TROPHY_PLATINUM_CANNOT_UNLOCK ((int32_t)0x8055160D)
#define RTC_UNIX_EPOCH_US 62135596800000000ull /* 0001-01-01 to 1970-01-01, in microseconds */
static struct {
    int loaded, count, listed;
    char dir[512], comm_id[16], title[128], description[1024];
    struct { int present; char grade; int hidden, pid, gid; char name[128], description[1024]; } t[TROPHY_MAX];
    uint64_t unlocked[TROPHY_MAX]; /* unix time, 0 = locked */
} trophies;
static pthread_mutex_t trophy_lock=PTHREAD_MUTEX_INITIALIZER;

static void trophy_field(char **line, char *out, size_t size) {
    char *tab=strchr(*line,'\t');
    size_t n=tab ? (size_t)(tab-*line) : strcspn(*line,"\r\n");
    if (out && size) { if (n>=size) n=size-1; memcpy(out,*line,n); out[n]=0; }
    *line=tab ? tab+1 : *line+strlen(*line);
}
static void trophy_save_path(char *out, size_t size) {
    snprintf(out,size,"%s/trophy/%s.txt",runtime_file_user_dir(),trophies.comm_id[0] ? trophies.comm_id : "trophies");
}
/* trophy_lock held. */
static void trophy_load(void) {
    if (trophies.loaded) return;
    trophies.loaded=1;
    const char *dir=getenv("LBP3_TROPHY_DIR");
    snprintf(trophies.dir,sizeof(trophies.dir),"%s",dir ? dir : "");
    char path[600], line[2048];
    snprintf(path,sizeof(path),"%s/trophies.txt",trophies.dir);
    FILE *f=dir ? fopen(path,"rb") : NULL;
    while (f && fgets(line,sizeof(line),f)) {
        char *p=line, field[16];
        trophy_field(&p,field,sizeof(field));
        if (!strcmp(field,"title")) {
            trophy_field(&p,trophies.comm_id,sizeof(trophies.comm_id));
            trophy_field(&p,trophies.title,sizeof(trophies.title));
            trophy_field(&p,trophies.description,sizeof(trophies.description));
            continue;
        }
        int id=atoi(field);
        if (id<0 || id>=TROPHY_MAX) continue;
        trophy_field(&p,field,sizeof(field)); trophies.t[id].grade=field[0];
        trophy_field(&p,field,sizeof(field)); trophies.t[id].hidden=atoi(field);
        trophy_field(&p,field,sizeof(field)); trophies.t[id].pid=atoi(field);
        trophy_field(&p,field,sizeof(field)); trophies.t[id].gid=atoi(field);
        trophy_field(&p,trophies.t[id].name,sizeof(trophies.t[id].name));
        trophy_field(&p,trophies.t[id].description,sizeof(trophies.t[id].description));
        trophies.t[id].present=1;
        if (id+1>trophies.count) trophies.count=id+1;
        trophies.listed=1;
    }
    if (f) fclose(f);
    /* No list (no trophy key): the trophies are the pictures TROP000.PNG, TROP001.PNG, ... */
    for (int id=0; dir && !trophies.listed && id<TROPHY_MAX; ++id) {
        snprintf(path,sizeof(path),"%s/TROP%03d.PNG",trophies.dir,id);
        FILE *icon=fopen(path,"rb");
        if (!icon) break;
        fclose(icon);
        trophies.t[id].present=1; trophies.t[id].grade='?'; trophies.t[id].pid=-1; trophies.t[id].gid=-1;
        trophies.count=id+1;
    }
    trophy_save_path(path,sizeof(path));
    f=fopen(path,"rb");
    while (f && fgets(line,sizeof(line),f)) {
        int id; unsigned long long when;
        if (sscanf(line,"%d %llu",&id,&when)==2 && id>=0 && id<TROPHY_MAX) trophies.unlocked[id]=when ? when : 1;
    }
    if (f) fclose(f);
    /* lbppc: unlocks LBPPC logged before this file existed (<user>/trophies.log) count as unlocked too. */
    char log_path[600];
    snprintf(log_path,sizeof(log_path),"%s/trophies.log",runtime_file_user_dir());
    f=fopen(log_path,"rb");
    while (f && fgets(line,sizeof(line),f)) {
        int id; unsigned long long when;
        if (sscanf(line,"%d %llu",&id,&when)==2 && id>=0 && id<TROPHY_MAX && !trophies.unlocked[id])
            trophies.unlocked[id]=when ? when : 1;
    }
    if (f) fclose(f);
    if (!lbp3gpu_trophies_enabled()) printf("Runtime: trophies: off (F1 > Trophies)\n");
    else printf("Runtime: trophies: %d%s, %s\n",trophies.count,trophies.listed ? "" : " (no names: no trophy key)",path);
}
/* trophy_lock held. */
static void trophy_save(void) {
    char path[600];
    snprintf(path,sizeof(path),"%s/trophy",runtime_file_user_dir());
    mkdir(path,0755);
    trophy_save_path(path,sizeof(path));
    char temp[620]; snprintf(temp,sizeof(temp),"%s.tmp",path);
    FILE *f=fopen(temp,"wb");
    if (!f) { printf("Runtime: trophies: cannot write %s\n",path); return; }
    for (int id=0;id<TROPHY_MAX;++id) if (trophies.unlocked[id]) fprintf(f,"%d %llu\n",id,(unsigned long long)trophies.unlocked[id]);
    fclose(f);
    remove(path);
    rename(temp,path);
}
static int trophy_grade(char grade) {
    return grade=='P' ? 1 : grade=='G' ? 2 : grade=='S' ? 3 : grade=='B' ? 4 : 0;
}
/* lbppc: "Trophy pop-ups", read at every unlock (the menu changes it live). Automatic: only with the trophy list, which
 * needs a key that opens this game's trophy file; without it a pop-up has no name to show. trophy_lock held. */
static int trophy_popups_on(void) {
    const int choice=lbp3gpu_trophy_popups();
    return choice==2 ? trophies.listed : choice;
}
/* trophy_lock held: the notice for trophy `id` (picture, name, grade). */
static void trophy_notice(int id) {
    if (!trophy_popups_on() || !lbp3gpu_trophies_enabled()) return;
    char icon[600];
    snprintf(icon,sizeof(icon),"%s/TROP%03d.PNG",trophies.dir,id);
    lbp3gpu_trophy_notice(trophies.dir[0] ? icon : NULL,trophies.t[id].name,trophy_grade(trophies.t[id].grade));
    /* lbppc: their notice sound (LBP3_TROPHY_SOUND, a WAV) is not played: no WAV player in this runtime. */
}
/* lbppc: the launcher's Trophies page reads <user>/trophies.log ("id unix-time" per line), also when the game was
 * started without it (shortcut, Steam). trophy_lock held. */
static void trophy_log(int id) {
    char path[600];
    snprintf(path,sizeof(path),"%s/trophies.log",runtime_file_user_dir());
    FILE *log=fopen(path,"a");
    if (log) { fprintf(log,"%d %lld\n",id,(long long)time(NULL)); fclose(log); }
}

/* The overlay's Trophies tab (trophy_info.h): a copy, taken under the lock. */
int runtime_trophy_count(char *title, uint64_t title_size) {
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    if (title && title_size) snprintf(title,title_size,"%s",trophies.title);
    const int count=trophies.count;
    pthread_mutex_unlock(&trophy_lock);
    return count;
}
int runtime_trophy_get(int index, RuntimeTrophy *out) {
    if (!out || index<0 || index>=TROPHY_MAX) return 0;
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    const int present=index<trophies.count && trophies.t[index].present;
    if (present) {
        int platinum=-1;
        for (int i=0;i<trophies.count;++i) if (trophies.t[i].grade=='P') { platinum=i; break; }
        memset(out,0,sizeof(*out));
        out->id=index;
        out->grade=trophies.t[index].grade;
        out->hidden=trophies.t[index].hidden;
        out->platinum_set=platinum>=0 && (index==platinum || trophies.t[index].pid==platinum);
        out->unlocked=trophies.unlocked[index];
        snprintf(out->name,sizeof(out->name),"%s",trophies.t[index].name);
        snprintf(out->description,sizeof(out->description),"%s",trophies.t[index].description);
        if (trophies.dir[0]) snprintf(out->icon,sizeof(out->icon),"%s/TROP%03d.PNG",trophies.dir,index);
    }
    pthread_mutex_unlock(&trophy_lock);
    return present;
}

static ABI int32_t trophy_context(int32_t *ctx,int32_t user,uint32_t label,uint64_t options) {
    (void)user; (void)label; (void)options;
    if (!ctx) return TROPHY_INVALID;
    *ctx=new_id(); return 0;
}
static ABI int32_t trophy_handle(int32_t *handle) { if (!handle) return TROPHY_INVALID; *handle=new_id(); return 0; }
static ABI int32_t trophy_register(int32_t ctx,int32_t handle,uint64_t options) {
    (void)options;
    if (ctx<=0) return TROPHY_INVALID_CONTEXT;
    if (handle<=0) return TROPHY_INVALID_HANDLE;
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    /* LBP3_TROPHY_TEST=1: one notice for the first trophy, =platinum: for the platinum; unlocks
     * nothing (overlay and sound check). */
    const char *test=getenv("LBP3_TROPHY_TEST");
    if (test && !strcmp(test,"1") && trophies.count) trophy_notice(trophies.count>1 ? 1 : 0);
    if (test && !strcmp(test,"platinum"))
        for (int id=0;id<trophies.count;++id) if (trophies.t[id].grade=='P') { trophy_notice(id); break; }
    pthread_mutex_unlock(&trophy_lock);
    return 0;
}
static ABI int32_t trophy_unlock(int32_t ctx,int32_t handle,int32_t id,int32_t *platinum) {
    if (ctx<=0) return TROPHY_INVALID_CONTEXT;
    if (handle<=0) return TROPHY_INVALID_HANDLE;
    if (id<0 || id>=TROPHY_MAX) return TROPHY_INVALID_ID;
    if (!platinum) return TROPHY_INVALID;
    *platinum=-1;
    if (!lbp3gpu_trophies_enabled()) return 0; /* PT3-TROPHY: trophies off: nothing unlocks or is saved */
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    int32_t result=0;
    if (trophies.count && !trophies.t[id].present) result=TROPHY_INVALID_ID;
    else if (trophies.unlocked[id]) result=TROPHY_ALREADY_UNLOCKED;
    else if (trophies.t[id].grade=='P') result=TROPHY_PLATINUM_CANNOT_UNLOCK;
    if (result) { pthread_mutex_unlock(&trophy_lock); return result; }
    trophies.unlocked[id]=(uint64_t)time(NULL);
    trophy_log(id);
    printf("Runtime: trophy %d unlocked: %s\n",id,trophies.t[id].name[0] ? trophies.t[id].name : "(no name)");
    trophy_notice(id);
    /* The platinum: every trophy whose parent it is now unlocked. */
    const int parent=trophies.t[id].pid;
    if (parent>=0 && parent<TROPHY_MAX && trophies.t[parent].grade=='P' && !trophies.unlocked[parent]) {
        int all=1;
        for (int i=0;i<trophies.count && all;++i)
            if (trophies.t[i].present && trophies.t[i].pid==parent && !trophies.unlocked[i]) all=0;
        if (all) {
            trophies.unlocked[parent]=trophies.unlocked[id];
            trophy_log(parent);
            *platinum=parent;
            printf("Runtime: platinum trophy %d unlocked: %s\n",parent,trophies.t[parent].name);
            trophy_notice(parent);
        }
    }
    trophy_save();
    pthread_mutex_unlock(&trophy_lock);
    return 0;
}
static ABI int32_t trophy_game_info(int32_t ctx,int32_t handle,void *details,void *data) {
    if (ctx<=0) return TROPHY_INVALID_CONTEXT;
    if (handle<=0) return TROPHY_INVALID_HANDLE;
    if (!details && !data) return TROPHY_INVALID;
    uint32_t total[5]={0}, unlocked[5]={0}; /* [0] all, then by grade 1..4 */
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    for (int id=0;id<trophies.count;++id) {
        if (!trophies.t[id].present) continue;
        const int grade=trophy_grade(trophies.t[id].grade);
        total[0]++; if (grade) total[grade]++;
        if (trophies.unlocked[id]) { unlocked[0]++; if (grade) unlocked[grade]++; }
    }
    if (details) { /* OrbisNpTrophyGameDetails, 0x4A0 bytes */
        uint64_t size; memcpy(&size,details,8);
        memset((char *)details+8,0,size>8 && size<4096 ? size-8 : 0);
        if (size>=0x4A0) {
            uint32_t counts[6]={0,total[0],total[1],total[2],total[3],total[4]}; /* groups: none */
            memcpy((char *)details+8,counts,sizeof(counts));
            snprintf((char *)details+32,128,"%s",trophies.title);
            snprintf((char *)details+160,1024,"%s",trophies.description);
        }
    }
    if (data) { /* OrbisNpTrophyGameData, 0x20 bytes */
        uint64_t size; memcpy(&size,data,8);
        memset((char *)data+8,0,size>8 && size<4096 ? size-8 : 0);
        if (size>=0x20) {
            uint32_t counts[6]={unlocked[0],unlocked[1],unlocked[2],unlocked[3],unlocked[4],
                                total[0] ? unlocked[0]*100/total[0] : 0};
            memcpy((char *)data+8,counts,sizeof(counts));
        }
    }
    pthread_mutex_unlock(&trophy_lock);
    return 0;
}
static ABI int32_t trophy_info(int32_t ctx,int32_t handle,int32_t id,void *details,void *data) {
    if (ctx<=0) return TROPHY_INVALID_CONTEXT;
    if (handle<=0) return TROPHY_INVALID_HANDLE;
    if (id<0 || id>=TROPHY_MAX) return TROPHY_INVALID_ID;
    if (!details && !data) return TROPHY_INVALID;
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    if (details) { /* OrbisNpTrophyDetails, 0x498 bytes */
        uint64_t size; memcpy(&size,details,8);
        memset((char *)details+8,0,size>8 && size<4096 ? size-8 : 0);
        if (size>=0x498) {
            int32_t fields[3]={id,trophy_grade(trophies.t[id].grade),trophies.t[id].gid};
            memcpy((char *)details+8,fields,sizeof(fields));
            ((uint8_t *)details)[20]=(uint8_t)(trophies.t[id].hidden!=0);
            snprintf((char *)details+24,128,"%s",trophies.t[id].name);
            snprintf((char *)details+152,1024,"%s",trophies.t[id].description);
        }
    }
    if (data) { /* OrbisNpTrophyData, 0x18 bytes */
        uint64_t size; memcpy(&size,data,8);
        memset((char *)data+8,0,size>8 && size<4096 ? size-8 : 0);
        if (size>=0x18) {
            memcpy((char *)data+8,&id,4);
            ((uint8_t *)data)[12]=(uint8_t)(trophies.unlocked[id]!=0);
            uint64_t tick=trophies.unlocked[id] ? trophies.unlocked[id]*1000000ull+RTC_UNIX_EPOCH_US : 0;
            memcpy((char *)data+16,&tick,8);
        }
    }
    pthread_mutex_unlock(&trophy_lock);
    return 0;
}
/* The flag set of 128 trophies; `count` = the number of trophies in the set. */
static ABI int32_t trophy_unlock_state(int32_t ctx,int32_t handle,uint32_t *flags,uint32_t *count) {
    if (!flags || !count) return TROPHY_INVALID;
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    memset(flags,0,16);
    pthread_mutex_lock(&trophy_lock);
    trophy_load();
    for (int id=0;id<TROPHY_MAX;++id) if (trophies.unlocked[id]) flags[id>>5]|=1u<<(id&31);
    *count=(uint32_t)trophies.count;
    pthread_mutex_unlock(&trophy_lock);
    return 0;
}
static ABI int32_t trophy_release(int32_t id) { return id>0 ? 0 : TROPHY_INVALID; }

/* lbppc: the trophy library, asked before runtime_services.c's table (and before the online one: trophies stay
 * local). */
static const RuntimeExport trophy_exports[]={
    {"sceNpTrophyCreateContext",trophy_context}, {"sceNpTrophyCreateHandle",trophy_handle},
    {"sceNpTrophyRegisterContext",trophy_register}, {"sceNpTrophyUnlockTrophy",trophy_unlock},
    {"sceNpTrophyGetGameInfo",trophy_game_info}, {"sceNpTrophyGetTrophyInfo",trophy_info},
    {"sceNpTrophyGetTrophyUnlockState",trophy_unlock_state},
    {"sceNpTrophyDestroyHandle",trophy_release}, {"sceNpTrophyDestroyContext",trophy_release},
};
uintptr_t runtime_trophies_resolve(const char *name) {
    return RUNTIME_LOOKUP(trophy_exports,name);
}

