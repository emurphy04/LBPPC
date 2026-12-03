// SPDX-License-Identifier: GPL-2.0-or-later
/* From LittleBigPlanet 3 PC (sethlikepie, Emre_exe; src/runtime_env_compat.c), adapted for LBPPC.
 *
 * LittleBigPlanet 3 PC's variable names keep working: LBP3_X sets BB_X when X is a name LBPPC inherited
 * (lbp3_env_aliases.inc), LBPPC_X for every other X, or nothing for the few listed as not mapped, unless the new
 * name is set already. The LBP3_X variable is removed either way, so a child process sees one name. run.py has done
 * this already (scripts/lbp3_compat.py), so this finds nothing there; it is for starts that bypass run.py.
 * A constructor, not main(): GPU code reads some variables during static initialization. Priority 101 runs before
 * every C++ static (65535). runtime_env_compat_report() logs what was mapped, once. */
#define _GNU_SOURCE
#include "runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* Windows variable names ignore case. */
#define OLD_ENVIRON _environ
#define SET_ENV(name, value) _putenv_s(name, value)
#define UNSET_ENV(name) _putenv_s(name, "")
#define PREFIX_CMP _strnicmp
#define NAME_CMP _stricmp
#else
#include <strings.h>
extern char **environ;
#define OLD_ENVIRON environ
#define SET_ENV(name, value) setenv(name, value, 0)
#define UNSET_ENV(name) unsetenv(name)
#define PREFIX_CMP strncasecmp
#define NAME_CMP strcasecmp
#endif

static const struct { const char *suffix, *name, *reason; } aliases[] = {
#include "lbp3_env_aliases.inc"
};

enum { MAX_OLD = 1024 };
static char mapped_names[4096];
static char ignored_names[2048];

static void note(char *list, size_t size, const char *old_name, const char *arrow, const char *new_name) {
    const size_t used = strlen(list);
    if (used + 1 >= size) return;
    snprintf(list + used, size - used, "%s%s%s%s", used ? ", " : "", old_name, arrow, new_name);
}

/* The name LBP3_<suffix> stands for in LBPPC, written to out; 0 when it is not mapped (*reason says why). */
int runtime_env_compat_name(const char *suffix, char *out, size_t size, const char **reason) {
    for (size_t i = 0; i < sizeof(aliases) / sizeof(*aliases); ++i) {
        if (NAME_CMP(aliases[i].suffix, suffix)) continue;
        if (reason) *reason = aliases[i].reason;
        if (!aliases[i].name) return 0;
        snprintf(out, size, "%s", aliases[i].name);
        return 1;
    }
    if (reason) *reason = "new name";
    snprintf(out, size, "LBPPC_%s", suffix);
    return 1;
}

void runtime_env_compat_apply(void) {
    static const char prefix[] = "LBP3_";
    const size_t length = sizeof(prefix) - 1;
    char *copies[MAX_OLD];
    int count = 0;
    /* Setting variables can move the block: take copies first. */
    for (char **entry = OLD_ENVIRON; entry && *entry && count < MAX_OLD; ++entry)
        if (!PREFIX_CMP(*entry, prefix, length)) copies[count++] = strdup(*entry);
    for (int i = 0; i < count; ++i) {
        if (!copies[i]) continue;
        char *equals = strchr(copies[i], '=');
        if (!equals || equals == copies[i] + length) { free(copies[i]); continue; }
        *equals = 0;
        char upper[256], new_name[256];
        const char *reason = NULL;
        snprintf(upper, sizeof(upper), "%s", copies[i] + length);
        for (char *c = upper; *c; ++c) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
        if (!runtime_env_compat_name(upper, new_name, sizeof(new_name), &reason)) {
            char why[320];
            snprintf(why, sizeof(why), " is not used (%s)", reason);
            note(ignored_names, sizeof(ignored_names), copies[i], why, "");
        } else if (!getenv(new_name)) {
            SET_ENV(new_name, equals + 1);
            note(mapped_names, sizeof(mapped_names), copies[i], "->", new_name);
        } else {
            note(ignored_names, sizeof(ignored_names), copies[i], " is ignored, set: ", new_name);
        }
        UNSET_ENV(copies[i]);
        free(copies[i]);
    }
}

/* Merge step G1: the vendored gpu/shadps4 from LittleBigPlanet 3 PC reads its switches under their LBP3_X names
 * (the rename to BB_X / LBPPC_X in the source is left to the import script, so their tree stays importable as it is).
 * After the mapping above, every BB_X or LBPPC_X that LBP3_X stands for is copied back under the LBP3_X name, so
 * their code sees what run.py, the launcher and players set. Never overwrites, never copies a name that is not
 * mapped (DATA_DIR, POKE, ...) or that maps elsewhere (LBPPC_PROFILE is ours; LBP3_PROFILE is their sampler's). */
static void runtime_env_compat_mirror(void) {
    static const char *const prefixes[] = {"BB_", "LBPPC_"};
    char *copies[MAX_OLD];
    int count = 0;
    for (char **entry = OLD_ENVIRON; entry && *entry && count < MAX_OLD; ++entry)
        for (size_t p = 0; p < 2; ++p)
            if (!PREFIX_CMP(*entry, prefixes[p], strlen(prefixes[p]))) { copies[count++] = strdup(*entry); break; }
    for (int i = 0; i < count; ++i) {
        if (!copies[i]) continue;
        char *equals = strchr(copies[i], '=');
        if (!equals) { free(copies[i]); continue; }
        *equals = 0;
        const char *suffix = copies[i] + (!PREFIX_CMP(copies[i], "BB_", 3) ? 3 : 6);
        char upper[256], mapped[256], old_name[272];
        snprintf(upper, sizeof(upper), "%s", suffix);
        for (char *c = upper; *c; ++c) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
        if (*upper && runtime_env_compat_name(upper, mapped, sizeof(mapped), NULL) && !NAME_CMP(mapped, copies[i])) {
            snprintf(old_name, sizeof(old_name), "LBP3_%s", upper);
            if (!getenv(old_name)) SET_ENV(old_name, equals + 1);
        }
        free(copies[i]);
    }
}

__attribute__((constructor(101))) static void runtime_env_compat_map(void) {
    runtime_env_compat_apply();
    runtime_env_compat_mirror();
}

void runtime_env_compat_report(void) {
    if (mapped_names[0]) printf("Compat: LittleBigPlanet 3 PC variables mapped: %s\n", mapped_names);
    if (ignored_names[0]) printf("Compat: LittleBigPlanet 3 PC variables: %s\n", ignored_names);
    mapped_names[0] = ignored_names[0] = 0;
}
