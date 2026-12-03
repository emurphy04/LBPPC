/* runtime_env_compat.c: LittleBigPlanet 3 PC's LBP3_* variables become LBPPC's names (inherited BB_X, new LBPPC_X,
 * a few not mapped); a name already set wins; the LBP3_ variable is gone afterwards. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/runtime.h"

#ifdef _WIN32
static void set(const char *name, const char *value) { _putenv_s(name, value); }
static void unset(const char *name) { _putenv_s(name, ""); }
#else
static void set(const char *name, const char *value) { setenv(name, value, 1); }
static void unset(const char *name) { unsetenv(name); }
#endif

static int is(const char *name, const char *value) {
    const char *v = getenv(name);
    return value ? v && !strcmp(v, value) : !v || !*v;
}

int main(void) {
    char name[256];
    const char *reason = NULL;
    /* The table: inherited, new, explicit, not mapped. */
    assert(runtime_env_compat_name("FPS_LIMIT", name, sizeof(name), &reason) && !strcmp(name, "BB_FPS_LIMIT"));
    assert(runtime_env_compat_name("60FPS", name, sizeof(name), &reason) && !strcmp(name, "LBPPC_60FPS"));
    assert(runtime_env_compat_name("RENDER_RES", name, sizeof(name), &reason) && !strcmp(name, "LBPPC_RENDER_RES"));
    assert(runtime_env_compat_name("PROFILE", name, sizeof(name), &reason) && !strcmp(name, "LBPPC_SAMPLER_PROFILE"));
    assert(!runtime_env_compat_name("DATA_DIR", name, sizeof(name), &reason) && reason && *reason);
    assert(!runtime_env_compat_name("ONLINE", name, sizeof(name), &reason));
    assert(!runtime_env_compat_name("POKE", name, sizeof(name), &reason));

    unset("BB_FPS_LIMIT"); unset("LBPPC_60FPS"); unset("LBPPC_RENDER_RES"); unset("BB_ONLINE"); unset("BB_READBACKS");
    set("LBP3_FPS_LIMIT", "60");
    set("LBP3_60FPS", "2");
    set("LBP3_RENDER_RES", "2560x1440");
    set("LBP3_ONLINE", "1");
    set("BB_READBACKS", "1");
    set("LBP3_READBACKS", "0");
    runtime_env_compat_apply();
    assert(is("BB_FPS_LIMIT", "60"));
    assert(is("LBPPC_60FPS", "2"));
    assert(is("LBPPC_RENDER_RES", "2560x1440"));
    assert(is("BB_ONLINE", NULL) && is("LBPPC_ONLINE", NULL)); /* online is ours to turn on */
    assert(is("BB_READBACKS", "1"));                           /* the name already set wins */
    assert(is("LBP3_FPS_LIMIT", NULL) && is("LBP3_60FPS", NULL) && is("LBP3_RENDER_RES", NULL) &&
           is("LBP3_ONLINE", NULL) && is("LBP3_READBACKS", NULL)); /* one name left for child processes */
    runtime_env_compat_report();
    runtime_env_compat_apply(); /* nothing left to map */
    puts("env compat: all checks passed");
    return 0;
}
