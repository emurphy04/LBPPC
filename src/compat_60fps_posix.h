/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Linux counterparts of the Win32 calls used by runtime_lbp3_60fps.c. Included from the
 * non-Windows branch of that file, after compat_posix.h (which supplies DWORD, HANDLE and the
 * memory/thread basics). Only declarations that the 60 fps implementation needs on Linux. */
#ifndef BB_COMPAT_60FPS_POSIX_H
#define BB_COMPAT_60FPS_POSIX_H
#ifndef _WIN32

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Page protections: the values double as mprotect() flags, so compat_posix.h's VirtualProtect
 * works unchanged. PAGE_GUARD is a marker only (Linux has no guard pages). */
#ifndef PAGE_READONLY
#define PAGE_READONLY PROT_READ
#endif
#ifndef PAGE_READWRITE
#define PAGE_READWRITE (PROT_READ | PROT_WRITE)
#endif
#ifndef PAGE_WRITECOPY
#define PAGE_WRITECOPY PAGE_READWRITE
#endif
#ifndef PAGE_EXECUTE
#define PAGE_EXECUTE PROT_EXEC
#endif
#ifndef PAGE_EXECUTE_WRITECOPY
#define PAGE_EXECUTE_WRITECOPY (PROT_READ | PROT_WRITE | PROT_EXEC)
#endif
#ifndef PAGE_GUARD
#define PAGE_GUARD 0x10000000u
#endif
#ifndef MEM_COMMIT
#define MEM_COMMIT 0x1000u
#endif
#ifndef MEM_FREE
#define MEM_FREE 0x10000u
#endif
#ifndef MEM_PRIVATE
#define MEM_PRIVATE 0x20000u
#endif
#ifndef MEM_MAPPED
#define MEM_MAPPED 0x40000u
#endif
#ifndef MEM_IMAGE
#define MEM_IMAGE 0x1000000u
#endif

typedef struct {
    void *BaseAddress;
    void *AllocationBase;
    DWORD AllocationProtect;
    unsigned short PartitionId;
    SIZE_T RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
} MEMORY_BASIC_INFORMATION;

/* The exclusive locks the diagnostics use around their files. */
typedef pthread_mutex_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define AcquireSRWLockExclusive(lock) pthread_mutex_lock(lock)
#define ReleaseSRWLockExclusive(lock) pthread_mutex_unlock(lock)

/* MSVC spellings of the atomics compat_posix.h has. */
#define _InterlockedExchange(target, value) InterlockedExchange((target), (value))

#define INVALID_FILE_ATTRIBUTES ((DWORD)0xffffffffu)
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
static inline DWORD GetFileAttributesA(const char *path) {
    struct stat st;
    if (!path || stat(path, &st)) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}
static inline BOOL DeleteFileA(const char *path) { return path && remove(path) == 0; }
static inline int compat60_putenv_s(const char *name, const char *value) {
    return (!value || !*value) ? unsetenv(name) : setenv(name, value, 1);
}
#define _putenv_s(name, value) compat60_putenv_s((name), (value))

/* VirtualQuery over /proc/self/maps. The diagnostics scan ranges region by region, and the
 * guest VMA table is not always enough (host stacks, hook space, the image). The snapshot is
 * kept for a few milliseconds so a scan walks one copy of the map. */
typedef struct { uintptr_t start, end; int prot, type; } Compat60Vma;
static Compat60Vma *compat60_vmas;
static size_t compat60_vma_count, compat60_vma_cap;
static long long compat60_vma_stamp;
static pthread_mutex_t compat60_vma_lock = PTHREAD_MUTEX_INITIALIZER;

static inline long long compat60_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000000ll + t.tv_nsec;
}
static void compat60_vma_refresh(void) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return;
    size_t n = 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        unsigned long long start = 0, end = 0;
        char perms[8] = {0};
        if (sscanf(line, "%llx-%llx %7s", &start, &end, perms) != 3 || end <= start) continue;
        if (n == compat60_vma_cap) {
            size_t cap = compat60_vma_cap ? compat60_vma_cap * 2 : 256;
            Compat60Vma *p = realloc(compat60_vmas, cap * sizeof *p);
            if (!p) break;
            compat60_vmas = p;
            compat60_vma_cap = cap;
        }
        int prot = 0;
        if (perms[0] == 'r') prot |= PROT_READ;
        if (perms[1] == 'w') prot |= PROT_WRITE;
        if (perms[2] == 'x') prot |= PROT_EXEC;
        int type = MEM_PRIVATE;
        int pos = 0;
        if (sscanf(line, "%*s %*s %*s %*s %*s %n", &pos) >= 0 && pos > 0) {
            while (line[pos] == ' ') ++pos;
            if (line[pos] && line[pos] != '[') type = (prot & PROT_EXEC) ? MEM_IMAGE : MEM_MAPPED;
        }
        compat60_vmas[n].start = (uintptr_t)start;
        compat60_vmas[n].end = (uintptr_t)end;
        compat60_vmas[n].prot = prot;
        compat60_vmas[n].type = type;
        ++n;
    }
    fclose(f);
    compat60_vma_count = n;
    compat60_vma_stamp = compat60_ns();
}
static SIZE_T VirtualQuery(const void *address, MEMORY_BASIC_INFORMATION *info, size_t info_size) {
    if (!info || info_size < sizeof(*info)) return 0;
    const uintptr_t a = (uintptr_t)address;
    pthread_mutex_lock(&compat60_vma_lock);
    if (!compat60_vma_count || compat60_ns() - compat60_vma_stamp > 10000000ll) compat60_vma_refresh();
    size_t lo = 0, hi = compat60_vma_count;
    while (lo < hi) { /* first entry whose start is greater than a */
        const size_t mid = lo + (hi - lo) / 2;
        if (compat60_vmas[mid].start <= a) lo = mid + 1; else hi = mid;
    }
    memset(info, 0, sizeof(*info));
    uintptr_t base, end;
    if (lo > 0 && a < compat60_vmas[lo - 1].end) {
        const Compat60Vma *v = &compat60_vmas[lo - 1];
        base = v->start;
        end = v->end;
        info->State = MEM_COMMIT;
        info->Protect = (DWORD)v->prot;
        info->Type = (DWORD)v->type;
    } else {
        /* A gap: to the next mapping, or to the end of the address space past the last one. */
        const uintptr_t prev_end = lo > 0 ? compat60_vmas[lo - 1].end : 0;
        const uintptr_t next_start = lo < compat60_vma_count ? compat60_vmas[lo].start : 0;
        base = a > prev_end ? a & ~(uintptr_t)0xfff : prev_end;
        end = next_start > base ? next_start : ~(uintptr_t)0;
        info->State = MEM_FREE;
    }
    info->BaseAddress = (void *)base;
    info->AllocationBase = (void *)base;
    info->RegionSize = (SIZE_T)(end - base);
    pthread_mutex_unlock(&compat60_vma_lock);
    return sizeof(*info);
}

#endif
#endif
