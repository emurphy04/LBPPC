/* SPDX-License-Identifier: GPL-2.0-or-later */
/* src/runtime_trophies.c (merge step X2): the trophy cases of LittleBigPlanet 3 PC's tests/test_services.c, plus
 * LBPPC's <user>/trophies.log (written on every unlock, read back as unlocked). Synthetic list, no game data. */
#define _GNU_SOURCE /* putenv under -std=c11 on Linux */
#undef NDEBUG /* the checks are asserts */
#include "../src/runtime_trophies.c"
#include <assert.h>

uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(table[i].name, nid)) return (uintptr_t)table[i].function;
    return 0;
}
static char test_user_dir[256];
const char *runtime_file_user_dir(void) { return test_user_dir; }
static int notices, last_notice_grade;
void lbp3gpu_trophy_notice(const char *icon, const char *name, int grade) { (void)icon; (void)name; notices++; last_notice_grade=grade; }
static int trophies_on=1;
int lbp3gpu_trophies_enabled(void) { return trophies_on; }
static int popups=2; /* automatic, the default */
int lbp3gpu_trophy_popups(void) { return popups; }

/* A trophy list as scripts/trophies.py writes it: platinum 0, gold 1 and bronze 2 under it,
 * and bronze 3 outside the platinum (a DLC-style group). */
static void write_trophy_list(const char *dir) {
    char path[400]; snprintf(path,sizeof(path),"%s/trophies.txt",dir);
    FILE *f=fopen(path,"wb"); assert(f);
    fputs("title\tNPWR00000_00\tTest Game\tA test\n"
          "0\tP\t0\t-1\t-1\tAll of them\tEvery trophy\n"
          "1\tG\t0\t0\t-1\tFirst\tThe first one\n"
          "2\tB\t1\t0\t-1\tSecond\tThe second one\n"
          "3\tB\t0\t-1\t1\tExtra\tNot for the platinum\n",f);
    fclose(f);
}
static int log_lines(void) {
    char path[400], line[64]; int n=0;
    snprintf(path,sizeof(path),"%s/trophies.log",test_user_dir);
    FILE *f=fopen(path,"rb");
    while (f && fgets(line,sizeof(line),f)) ++n;
    if (f) fclose(f);
    return n;
}

int main(void) {
    char trophy_dir[300];
    const char *tmp=getenv("TMPDIR") ? getenv("TMPDIR") : getenv("TEMP") ? getenv("TEMP") : "/tmp";
    snprintf(test_user_dir,sizeof(test_user_dir),"%s/trophies-test-%d",tmp,(int)time(NULL));
    mkdir(test_user_dir,0755);
    snprintf(trophy_dir,sizeof(trophy_dir),"%s/trophy-list",test_user_dir);
    mkdir(trophy_dir,0755);
    write_trophy_list(trophy_dir);
    /* LBPPC logged trophy 3 before the merge: it counts as unlocked. */
    { char path[400]; snprintf(path,sizeof(path),"%s/trophies.log",test_user_dir);
      FILE *f=fopen(path,"wb"); assert(f); fputs("3 1700000000\n",f); fclose(f); }
    static char trophy_env[320]; /* putenv keeps the string (Windows has no setenv) */
    snprintf(trophy_env,sizeof(trophy_env),"LBP3_TROPHY_DIR=%s",trophy_dir);
    putenv(trophy_env);
    assert(runtime_trophies_resolve("sceNpTrophyUnlockTrophy")==(uintptr_t)trophy_unlock);
    assert(runtime_trophies_resolve("sceNpTrophyGetTrophyUnlockState")==(uintptr_t)trophy_unlock_state);
    assert(!runtime_trophies_resolve("sceNpCommerceDialogOpen"));
    uint32_t flags[4]={~0u,~0u,~0u,~0u}, count=7;
    int32_t platinum=5;
    assert(trophy_register(1,1,0)==0);
    assert(trophy_unlock_state(1,1,flags,&count)==0 && flags[0]==0x8 && !flags[3] && count==4);
    assert(trophy_unlock_state(1,1,NULL,&count)==TROPHY_INVALID && trophy_release(0)==TROPHY_INVALID);
    assert(trophy_unlock(1,1,0,&platinum)==TROPHY_PLATINUM_CANNOT_UNLOCK);
    assert(trophy_unlock(1,1,9,&platinum)==TROPHY_INVALID_ID && trophy_unlock(1,1,1,NULL)==TROPHY_INVALID);
    assert(trophy_unlock(1,1,3,&platinum)==TROPHY_ALREADY_UNLOCKED);
    /* Trophies off (LBPPC_TROPHIES=0): the game is told it worked; nothing unlocks, is logged or pops up. */
    trophies_on=0;
    assert(trophy_unlock(1,1,1,&platinum)==0 && platinum==-1 && notices==0 && log_lines()==1);
    trophies_on=1;
    assert(trophy_unlock(1,1,1,&platinum)==0 && platinum==-1 && notices==1 && last_notice_grade==2 && log_lines()==2);
    assert(trophy_unlock(1,1,1,&platinum)==TROPHY_ALREADY_UNLOCKED && notices==1);
    assert(trophy_unlock(1,1,2,&platinum)==0 && platinum==0 && notices==3 && last_notice_grade==1);
    assert(log_lines()==4); /* 3 (before), 1, 2 and the platinum 0 */
    assert(trophy_unlock_state(1,1,flags,&count)==0 && flags[0]==0xf && count==4);
    unsigned char game_details[0x4A0]={0}, game_data[0x20]={0}, details[0x498]={0}, data[0x18]={0};
    uint64_t size=sizeof(game_details); memcpy(game_details,&size,8);
    size=sizeof(game_data); memcpy(game_data,&size,8);
    size=sizeof(details); memcpy(details,&size,8);
    size=sizeof(data); memcpy(data,&size,8);
    assert(trophy_game_info(1,1,game_details,game_data)==0);
    uint32_t numbers[6];
    memcpy(numbers,game_details+8,sizeof(numbers)); /* groups, all, platinum, gold, silver, bronze */
    assert(numbers[1]==4 && numbers[2]==1 && numbers[3]==1 && numbers[4]==0 && numbers[5]==2);
    assert(!strcmp((char *)game_details+32,"Test Game"));
    memcpy(numbers,game_data+8,sizeof(numbers)); /* unlocked: all, by grade, percentage */
    assert(numbers[0]==4 && numbers[5]==100);
    assert(trophy_info(1,1,2,details,data)==0);
    int32_t id, grade; memcpy(&id,details+8,4); memcpy(&grade,details+12,4);
    assert(id==2 && grade==4 && details[20]==1 && !strcmp((char *)details+24,"Second"));
    uint64_t tick; memcpy(&tick,data+16,8);
    assert(data[12]==1 && tick>RTC_UNIX_EPOCH_US);
    char title[64]; RuntimeTrophy entry;
    assert(runtime_trophy_count(title,sizeof(title))==4 && !strcmp(title,"Test Game"));
    assert(runtime_trophy_get(2,&entry) && entry.grade=='B' && entry.hidden==1 && entry.platinum_set && entry.unlocked);
    assert(!strcmp(entry.name,"Second") && strstr(entry.icon,"TROP002.PNG"));
    assert(runtime_trophy_get(3,&entry) && !entry.platinum_set && !runtime_trophy_get(4,&entry));
    /* "Trophy pop-ups" without a key: only the title line and the pictures. Automatic shows nothing, On shows a notice,
     * Off none; every unlock is recorded and listed either way. */
    char path[400];
    snprintf(path,sizeof(path),"%s/trophies.txt",trophy_dir);
    { FILE *f=fopen(path,"wb"); assert(f); fputs("title\tNPWR99999_00\t\t\n",f); fclose(f); }
    for (int i=0;i<4;++i) {
        snprintf(path,sizeof(path),"%s/TROP%03d.PNG",trophy_dir,i);
        FILE *f=fopen(path,"wb"); assert(f); fclose(f);
    }
    snprintf(path,sizeof(path),"%s/trophies.log",test_user_dir);
    remove(path);
    memset(&trophies,0,sizeof(trophies));
    notices=0;
    popups=2;
    assert(trophy_unlock(1,1,0,&platinum)==0 && notices==0);
    popups=1;
    assert(trophy_unlock(1,1,1,&platinum)==0 && notices==1 && last_notice_grade==0);
    popups=0;
    assert(trophy_unlock(1,1,2,&platinum)==0 && notices==1 && log_lines()==3);
    assert(trophy_unlock_state(1,1,flags,&count)==0 && flags[0]==0x7 && count==4);
    assert(runtime_trophy_get(0,&entry) && entry.unlocked && entry.grade=='?');
    printf("trophies-test: all passed\n");
    return 0;
}
