/* #52: on Linux a game file is found whatever the capital letters of its folders and name on disk, in the game
 * folder and in the update folder (src/runtime_file.c fold_case). Windows needs nothing: its file system ignores
 * case, and the test only checks there that the paths still resolve.
 * build: cc -std=c11 -Isrc tests/test_file_case.c src/runtime_file.c -pthread -o out/file-case-test */
#define _GNU_SOURCE
#include "runtime.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* What runtime_file.c needs from the rest of the runtime. */
static int32_t guest_errno;
int32_t *runtime_errno(void) { return &guest_errno; }
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) {
    (void)table; (void)count; (void)nid; return 0;
}

static void write_file(const char *path) { FILE *f=fopen(path,"w"); assert(f); fputs("x",f); fclose(f); }

int main(void) {
    char root[]="/tmp/lbppc-case-XXXXXX", path[512], out[1024];
    assert(mkdtemp(root));
    snprintf(path,sizeof(path),"%s/game",root); mkdir(path,0755);
    snprintf(path,sizeof(path),"%s/game/Gamedata",root); mkdir(path,0755);
    snprintf(path,sizeof(path),"%s/game/Gamedata/chunk1_001.farc",root); write_file(path);
    snprintf(path,sizeof(path),"%s/update",root); mkdir(path,0755);
    snprintf(path,sizeof(path),"%s/update/PATCH_001.FARC",root); write_file(path);
    snprintf(path,sizeof(path),"%s/game",root);
    snprintf(out,sizeof(out),"%s/user",root);
    runtime_file_configure(path,out);
    snprintf(path,sizeof(path),"%s/update",root);
    runtime_file_set_update(path);
    struct stat s;

    /* the game folder: a folder and a file name in other case */
    assert(!runtime_file_translate("/app0/gamedata/Chunk1_001.farc",out,sizeof(out)));
    assert(!stat(out,&s));
    snprintf(path,sizeof(path),"%s/game/Gamedata/chunk1_001.farc",root);
    assert(!strcmp(out,path));
    /* the update folder before the game's */
    assert(!runtime_file_translate("/app0/patch_001.farc",out,sizeof(out)));
    assert(!stat(out,&s));
    snprintf(path,sizeof(path),"%s/update/PATCH_001.FARC",root);
    assert(!strcmp(out,path));
    /* a path written as on disk is unchanged */
    assert(!runtime_file_translate("/app0/Gamedata/chunk1_001.farc",out,sizeof(out)));
    snprintf(path,sizeof(path),"%s/game/Gamedata/chunk1_001.farc",root);
    assert(!strcmp(out,path));
    /* a file that isn't there in any case stays missing */
    assert(!runtime_file_translate("/app0/gamedata/missing.farc",out,sizeof(out)));
    assert(stat(out,&s));
    /* writable folders are not folded (they are LBPPC's own, written with the game's names) */
    assert(!runtime_file_translate("/temp0/A.txt",out,sizeof(out)));
    assert(strstr(out,"/user/temp0/A.txt"));
    puts("file case: all passed");
    return 0;
}
