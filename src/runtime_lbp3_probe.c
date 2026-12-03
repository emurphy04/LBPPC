/* SPDX-License-Identifier: GPL-2.0-or-later */
/* LBP3 60 fps diagnostics: which memory does the extra (interpolated) frame write, and who writes it?
 * LBP3_60FPS_PROBE=<seconds since start>[,<report file>] (Windows only; mode >= 1).
 * From the first pass with an extra frame after <seconds>:
 *   pass 0  hash every committed page (guest range, guest image data, low host memory), run the
 *           extra frame, hash again: pages it touched (plus whatever other threads wrote meanwhile)
 *   pass 1  same hashes around a sleep as long as that extra frame: background ("noise") pages
 *   pass 2  copy the touched pages, run the extra frame, diff 4-byte words -> clusters; the values
 *           of each cluster's first word are then sampled after the real frame and the next two
 *           extra/real frames (accumulators advance on every frame, idempotent writes repeat)
 *   pass 3+ hardware write watchpoints (4 per pass, every thread) on the cluster starts during the
 *           extra frame only: the first writer of each (thread, guest offset, frame chain)
 * The report lists every cluster with its writer; the stall while hashing (~1 s) is expected. */
#include "runtime.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>

typedef struct { uintptr_t start, end; } Range;
typedef struct {
    uintptr_t addr; uint32_t bytes; int noise;
    uint32_t v[6]; /* first word: before extra, after extra, after real, after extra+1, after real+1, after extra+2 */
    int hit; uintptr_t rip; char thread[24]; uintptr_t chain[14];
} Cluster;

static unsigned char *image; static uint64_t image_size;
static double start_s = -1; static char out_path[512] = "lbp3_probe.txt";
static char trigger_path[512]; /* LBP3_60FPS_PROBE_TRIGGER: also wait for this file (deleted when seen) */
static int phase = -1; /* -1 waiting, 0..2 as above, 3 watching, 4 done */
static Range *ranges; static size_t nranges, range_cap;
static uint64_t *hash0, *hash1, *noise_hash; static size_t npages;
static unsigned char *changed; /* per page: 1 extra frame wrote, 2 noise too */
static unsigned char *copy; static uintptr_t *copy_pages; static size_t ncopy;
static Cluster *clusters; static size_t nclusters;
static size_t watch_next; static int value_step;
static double mid_ms;
static size_t dense_pages;

static double now_s(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
static double t_launch;

void lbp3_probe_init(unsigned char *img, uint64_t size) {
    const char *v = getenv("LBP3_60FPS_PROBE");
    if (!v || !*v) return;
    start_s = atof(v);
    const char *comma = strchr(v, ',');
    if (comma && comma[1]) snprintf(out_path, sizeof(out_path), "%s", comma + 1);
    image = img; image_size = size;
    t_launch = now_s();
    const char *t = getenv("LBP3_60FPS_PROBE_TRIGGER");
    if (t && *t) { snprintf(trigger_path, sizeof(trigger_path), "%s", t); DeleteFileA(trigger_path); }
    printf("LBP3 probe: armed at %.0f s%s%s, report %s\n", start_s, trigger_path[0] ? " + trigger file " : "",
           trigger_path, out_path);
}

static int readable(DWORD p) {
    if (p & (PAGE_GUARD | PAGE_NOACCESS)) return 0;
    return (p & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                 PAGE_EXECUTE_WRITECOPY)) != 0;
}
static void add_range(uintptr_t s, uintptr_t e) {
    if (nranges == range_cap) { range_cap = range_cap ? range_cap * 2 : 1024; ranges = realloc(ranges, range_cap * sizeof(Range)); }
    ranges[nranges++] = (Range){s, e};
    npages += (e - s) >> 12;
}
/* Committed readable memory: the guest image (writable parts), and everything private/mapped
 * below the end of the PS4 user range except other host modules. */
static void enumerate(void) {
    nranges = 0; npages = 0;
    const uintptr_t lo = (uintptr_t)image, hi = (uintptr_t)image + image_size;
    uintptr_t a = 0x10000;
    MEMORY_BASIC_INFORMATION m;
    while (a < UINT64_C(0xfc00000000) && VirtualQuery((void *)a, &m, sizeof(m))) {
        const uintptr_t s = (uintptr_t)m.BaseAddress, e = s + m.RegionSize;
        if (m.State == MEM_COMMIT && readable(m.Protect)) {
            const int in_image = s < hi && e > lo;
            const int writable = (m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
            if ((in_image && writable) || (!in_image && s >= UINT64_C(0x1000000000) && m.Type != MEM_IMAGE))
                add_range(s, e);
        }
        a = e;
    }
}
static uint64_t page_hash(const uint64_t *p) {
    uint64_t a = 0, b = 0, c = 0, d = 0;
    for (int i = 0; i < 512; i += 4) {
        a = (a ^ p[i]) * 0x9e3779b97f4a7c15ull; b = (b ^ p[i + 1]) * 0xc2b2ae3d27d4eb4full;
        c = (c ^ p[i + 2]) * 0x165667b19e3779f9ull; d = (d ^ p[i + 3]) * 0x27d4eb2f165667c5ull;
    }
    return a ^ (b << 1) ^ (c << 2) ^ (d << 3);
}
/* ReadProcessMemory on ourselves: a region freed meanwhile fails instead of faulting. */
static int safe_read(uintptr_t a, void *buf, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (const void *)a, buf, n, &got) && got == n;
}
static void hash_all(uint64_t *out) { /* guest memory only: freed while hashing is not expected */
    size_t k = 0;
    for (size_t r = 0; r < nranges; ++r)
        for (uintptr_t a = ranges[r].start; a < ranges[r].end; a += 4096) out[k++] = page_hash((const uint64_t *)a);
}
static uintptr_t page_addr(size_t k) {
    for (size_t r = 0; r < nranges; ++r) {
        const size_t n = (ranges[r].end - ranges[r].start) >> 12;
        if (k < n) return ranges[r].start + (k << 12);
        k -= n;
    }
    return 0;
}

/* ---- hardware watchpoints on every thread ---- */
static uintptr_t watch_addr[4]; static size_t watch_cluster[4]; static int watch_count;
static volatile LONG watch_active;
static void set_debug(CONTEXT *c, int arm) {
    c->Dr0 = arm && watch_count > 0 ? watch_addr[0] : 0;
    c->Dr1 = arm && watch_count > 1 ? watch_addr[1] : 0;
    c->Dr2 = arm && watch_count > 2 ? watch_addr[2] : 0;
    c->Dr3 = arm && watch_count > 3 ? watch_addr[3] : 0;
    uint64_t d7 = 0;
    if (arm)
        for (int i = 0; i < watch_count; ++i) d7 |= (UINT64_C(1) << (2 * i)) | (UINT64_C(1) << (16 + 4 * i)) | (UINT64_C(3) << (18 + 4 * i));
    c->Dr7 = d7;
    c->Dr6 = 0;
}
static DWORD main_tid;
static DWORD WINAPI arm_thread(void *arg) {
    const int arm = (int)(intptr_t)arg;
    if (main_tid) { /* the extra frame's own thread only */
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, main_tid);
        if (t && SuspendThread(t) != (DWORD)-1) {
            CONTEXT c = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
            if (GetThreadContext(t, &c)) { set_debug(&c, arm); c.ContextFlags = CONTEXT_DEBUG_REGISTERS; SetThreadContext(t, &c); }
            ResumeThread(t);
        }
        if (t) CloseHandle(t);
        return 0;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 te = {.dwSize = sizeof(te)};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) != (DWORD)-1) {
            CONTEXT c = {.ContextFlags = CONTEXT_DEBUG_REGISTERS};
            if (GetThreadContext(t, &c)) { set_debug(&c, arm); c.ContextFlags = CONTEXT_DEBUG_REGISTERS; SetThreadContext(t, &c); }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    return 0;
}
static void arm_all(int arm) {
    watch_active = arm;
    if (!getenv("LBP3_60FPS_PROBE_ALL")) main_tid = GetCurrentThreadId();
    HANDLE h = CreateThread(NULL, 0, arm_thread, (void *)(intptr_t)arm, 0, NULL);
    if (h) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
}
static int read_q(uintptr_t a, uint64_t *v) {
    MEMORY_BASIC_INFORMATION m;
    if (!a || (a & 7) || !VirtualQuery((void *)a, &m, sizeof(m)) || m.State != MEM_COMMIT || !readable(m.Protect)) return 0;
    *v = *(volatile uint64_t *)a;
    return 1;
}
static LONG CALLBACK watch_veh(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *c = e->ContextRecord;
    const uint64_t hits = c->Dr6 & 0xf;
    if (!hits || !clusters) return EXCEPTION_CONTINUE_SEARCH;
    for (int i = 0; i < watch_count; ++i) {
        if (!(hits & (1u << i))) continue;
        Cluster *k = &clusters[watch_cluster[i]];
        if (watch_active && !k->hit) {
            k->hit = 1;
            k->rip = c->Rip;
            snprintf(k->thread, sizeof(k->thread), "%s", runtime_thread_name());
            uint64_t fp = c->Rbp, ret, next;
            for (int j = 0; j < 14 && read_q(fp + 8, &ret) && read_q(fp, &next); ++j) {
                k->chain[j] = ret;
                if (next <= fp) break;
                fp = next;
            }
        }
        c->Dr7 &= ~(UINT64_C(1) << (2 * i)); /* this thread: first hit only */
    }
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static uint32_t word(uintptr_t a) { uint32_t v; return safe_read(a, &v, 4) ? v : 0xdeadbeef; }
static void sample_values(int slot) {
    for (size_t i = 0; i < nclusters; ++i) clusters[i].v[slot] = word(clusters[i].addr);
}
static const char *where(uintptr_t a, char *buf, size_t n) {
    if (a >= (uintptr_t)image && a < (uintptr_t)image + image_size) snprintf(buf, n, "g+0x%llx", (unsigned long long)(a - (uintptr_t)image));
    else {
        HMODULE mod = NULL; char path[MAX_PATH] = "";
        if (a > 0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &mod) &&
            mod && GetModuleFileNameA(mod, path, sizeof(path))) {
            const char *s = strrchr(path, '\\');
            snprintf(buf, n, "%s+0x%llx", s ? s + 1 : path, (unsigned long long)(a - (uintptr_t)mod));
        } else snprintf(buf, n, "%llx", (unsigned long long)a);
    }
    return buf;
}
static void report(void) {
    FILE *f = fopen(out_path, "w");
    if (!f) return;
    fprintf(f, "# LBP3 extra-frame write probe: %zu clusters; image %p\n# addr bytes noise | first word: before-extra after-extra after-real after-extra1 after-real1 after-extra2 | writer thread chain\n",
            nclusters, (void *)image);
    char b[96];
    for (size_t i = 0; i < nclusters; ++i) {
        const Cluster *k = &clusters[i];
        fprintf(f, "%llx %u %d |", (unsigned long long)k->addr, k->bytes, k->noise);
        for (int j = 0; j < 6; ++j) { float fl; memcpy(&fl, &k->v[j], 4); fprintf(f, " %08x(%g)", k->v[j], fl); }
        if (k->hit) {
            fprintf(f, " | %s %s", where(k->rip, b, sizeof(b)), k->thread);
            for (int j = 0; j < 14 && k->chain[j]; ++j) fprintf(f, " %s", where(k->chain[j], b, sizeof(b)));
        } else fprintf(f, " | -");
        if (getenv("LBP3_60FPS_PROBE_CTX") && !k->noise && k->v[0] != k->v[1]) { /* lbp3: B3-MANGLE diagnostics: owner guess = nearest image pointer at or below */
            MEMORY_BASIC_INFORMATION mi;
            for (uintptr_t a = k->addr & ~(uintptr_t)7, n = 0; n < 0x100 && a >= 8; a -= 8, ++n) {
                if (!VirtualQuery((void *)a, &mi, sizeof(mi)) || mi.State != MEM_COMMIT || !readable(mi.Protect)) break;
                const uint64_t q = *(const uint64_t *)a;
                if (q >= (uint64_t)(uintptr_t)image && q < (uint64_t)(uintptr_t)image + image_size) {
                    fprintf(f, " | owner? %llx-%llx vt img+%llx", (unsigned long long)a, (unsigned long long)(k->addr - a),
                            (unsigned long long)(q - (uint64_t)(uintptr_t)image));
                    break;
                }
            }
        }
        fputc('\n', f);
    }
    fclose(f);
    printf("LBP3 probe: report written (%zu clusters) to %s\n", nclusters, out_path);
    fflush(stdout);
}

/* Called by the 60 fps hook around the extra frame and after the real flip. */
int lbp3_probe_before_mid(void) {
    if (start_s < 0 || phase == 4) return 0;
    if (phase == -1) {
        if (now_s() - t_launch < start_s) return 0;
        if (trigger_path[0]) {
            if (GetFileAttributesA(trigger_path) == INVALID_FILE_ATTRIBUTES) return 0;
            DeleteFileA(trigger_path);
            printf("LBP3 probe: trigger file seen at %.1f s\n", now_s() - t_launch);
        }
        enumerate();
        hash0 = malloc(npages * 8); hash1 = malloc(npages * 8); noise_hash = malloc(npages * 8);
        changed = calloc(npages, 1);
        printf("LBP3 probe: %zu ranges, %zu MiB; >= 64 MiB:", nranges, npages >> 8);
        for (size_t r = 0; r < nranges; ++r)
            if (ranges[r].end - ranges[r].start >= (64u << 20))
                printf(" %llx+%lluM", (unsigned long long)ranges[r].start, (unsigned long long)((ranges[r].end - ranges[r].start) >> 20));
        printf("\n");
        fflush(stdout);
        const double th = now_s();
        hash_all(hash0);
        printf("LBP3 probe: hash %.2f s\n", now_s() - th);
        fflush(stdout);
        phase = 0;
        mid_ms = now_s();
        return 1;
    }
    if (phase == 1) { /* noise window */
        hash_all(hash0);
        Sleep((DWORD)(mid_ms * 1000.0 + 1));
        hash_all(noise_hash);
        size_t n = 0;
        for (size_t k = 0; k < npages; ++k) if (noise_hash[k] != hash0[k] && changed[k]) { changed[k] = 2; ++n; }
        printf("LBP3 probe: noise pages among them %zu\n", n);
        /* copy the touched pages */
        ncopy = 0;
        for (size_t k = 0; k < npages; ++k) if (changed[k]) ++ncopy;
        copy = malloc(ncopy * 4096); copy_pages = malloc(ncopy * sizeof(uintptr_t));
        size_t j = 0;
        for (size_t k = 0; k < npages; ++k) if (changed[k]) { copy_pages[j] = page_addr(k) | (changed[k] == 2); ++j; }
        phase = 2; /* copy now: after_mid of this same pass diffs against it */
    }
    if (phase == 2) {
        for (size_t j = 0; j < ncopy; ++j) {
            const uintptr_t a = copy_pages[j] & ~(uintptr_t)0xfff;
            if (!safe_read(a, copy + j * 4096, 4096)) memset(copy + j * 4096, 0, 4096);
        }
        return 1;
    }
    if (phase == 3 && getenv("LBP3_60FPS_PROBE_NOWATCH")) { /* F47: values only, no hardware watches */
        if (value_step >= 6) { report(); phase = 4; }
        return 0;
    }
    if (phase == 3) {
        watch_count = 0;
        while (watch_count < 4 && watch_next < nclusters) {
            watch_cluster[watch_count] = watch_next;
            watch_addr[watch_count] = clusters[watch_next].addr & ~(uintptr_t)3;
            ++watch_count; ++watch_next;
        }
        if (!watch_count) {
            if (value_step >= 6) { report(); phase = 4; }
            return 0;
        }
        if ((watch_next / 4) % 250 == 0) report();
        arm_all(1);
        return 1;
    }
    return 0;
}
void lbp3_probe_after_mid(void) {
    if (phase == 0) {
        mid_ms = now_s() - mid_ms;
        hash_all(hash1);
        size_t n = 0;
        for (size_t k = 0; k < npages; ++k) if (hash1[k] != hash0[k]) { changed[k] = 1; ++n; }
        printf("LBP3 probe: extra frame (%.1f ms) touched %zu pages\n", mid_ms * 1000.0, n);
        fflush(stdout);
        phase = 1;
        return;
    }
    if (phase == 2) {
        /* clusters of changed 4-byte words (gaps <= 16 bytes merge) */
        size_t cap = 4096;
        clusters = malloc(cap * sizeof(Cluster)); nclusters = 0;
        for (size_t j = 0; j < ncopy; ++j) {
            const uintptr_t a = copy_pages[j] & ~(uintptr_t)0xfff;
            static uint32_t cur[1024];
            if (!safe_read(a, cur, 4096)) continue;
            const uint32_t *old = (const uint32_t *)(copy + j * 4096);
            int diff = 0;
            for (int w = 0; w < 1024; ++w) diff += old[w] != cur[w];
            if (diff > 192) { ++dense_pages; continue; } /* buffers (commands, vertices, lists) */
            for (int w = 0; w < 1024; ++w) {
                if (old[w] == cur[w]) continue;
                const uintptr_t at = a + 4 * (uintptr_t)w;
                Cluster *last = nclusters ? &clusters[nclusters - 1] : NULL;
                if (last && at <= last->addr + last->bytes + 16) { last->bytes = (uint32_t)(at + 4 - last->addr); continue; }
                if (nclusters == cap) { cap *= 2; clusters = realloc(clusters, cap * sizeof(Cluster)); }
                Cluster *k = &clusters[nclusters++];
                memset(k, 0, sizeof(*k));
                k->addr = at; k->bytes = 4; k->noise = (int)(copy_pages[j] & 1); k->v[0] = old[w];
            }
        }
        free(copy); copy = NULL;
        sample_values(1);
        /* small clusters first (fields), noise pages last */
        for (size_t i = 1; i < nclusters; ++i) { /* insertion sort by (noise, bytes > 64) keeps address order inside */
            Cluster k = clusters[i]; size_t j = i;
            const int key = k.noise * 2 + (k.bytes > 64);
            while (j > 0 && clusters[j - 1].noise * 2 + (clusters[j - 1].bytes > 64) > key) { clusters[j] = clusters[j - 1]; --j; }
            clusters[j] = k;
        }
        printf("LBP3 probe: %zu clusters of changed words\n", nclusters);
        fflush(stdout);
        if (nclusters > 6000) nclusters = 6000;
        value_step = 2;
        phase = 3;
        static int veh;
        if (!veh && !getenv("LBP3_60FPS_PROBE_NOWATCH")) { AddVectoredExceptionHandler(1, watch_veh); veh = 1; }
        return;
    }
    if (phase == 3) {
        if (watch_count && watch_active) arm_all(0);
        if (value_step == 3) { sample_values(3); value_step = 4; }
        else if (value_step == 5) { sample_values(5); value_step = 6; }
    }
}
void lbp3_probe_after_real(void) {
    if (phase != 3) return;
    if (value_step == 2) { sample_values(2); value_step = 3; }
    else if (value_step == 4) { sample_values(4); value_step = 5; }
}
#else
void lbp3_probe_init(unsigned char *img, uint64_t size) { (void)img; (void)size; }
int lbp3_probe_before_mid(void) { return 0; }
void lbp3_probe_after_mid(void) {}
void lbp3_probe_after_real(void) {}
#endif
