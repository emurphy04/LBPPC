/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <math.h>
#include <cpuid.h>
#include <time.h>
#include <pthread.h>
#include "runtime.h"
#include "gpu/bbgpu.h"
#include "gpu/lbp3gpu.h" /* lbp3gpu_set_runtime (merge M-R7) */
#include "p31d_sort_guard.h" /* the draw-list sort guard's rule (render pipeline P3.1d) */
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <timeapi.h>
#include <x86intrin.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include "compat_posix.h"
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static uint64_t image_size_hint;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
int vulkan_smoke(void);

static void fail(const char *message) { fprintf(stderr, "ERROR: %s\n", message); exit(1); }
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
/* BB_TRACE=prefix,prefix: imports whose names start with one of them log each call (name, first three
 * arguments; the first 30 calls of each, then every 1000th) before going on to their implementation. */
typedef struct { const char *name; unsigned long calls; } TraceTarget;
static ABI void trace_call(TraceTarget *t, uint64_t a, uint64_t b, uint64_t c) {
    unsigned long n=__atomic_add_fetch(&t->calls,1,__ATOMIC_RELAXED);
    static FILE *out;
    if (!out) { const char *f=getenv("BB_TRACE_FILE"); out=f ? fopen(f,"w") : stderr; if (!out) out=stderr; }
    /* The guest's return address: the first image address above this frame (the wrapper saved seven registers). */
    uint64_t from=(uint64_t)(uintptr_t)image;
    {
        const uint64_t *f=(const uint64_t *)__builtin_frame_address(0);
        for (int k=1;k<32;++k) if (f[k]-(uint64_t)(uintptr_t)image<0xe00000) { from=f[k]; break; } /* eboot code, not data */
    }
    if (n<=30 || n%1000==0)
        fprintf(out,"TRACE %s(0x%" PRIx64 ", 0x%" PRIx64 ", 0x%" PRIx64 ") #%lu from g%llx thread %lu\n",t->name,a,b,c,n,
                (unsigned long long)(from-(uint64_t)(uintptr_t)image),(unsigned long)GetCurrentThreadId());
}
static void *allocate(size_t size);
static uintptr_t trace_wrap(uintptr_t target, const char *name) {
    static const char *prefixes;
    static unsigned char *code;
    static size_t used, capacity;
    if (!prefixes) prefixes=getenv("BB_TRACE") ? getenv("BB_TRACE") : "";
    if (!*prefixes || !name) return target;
    int match=0;
    for (const char *p=prefixes; *p && !match;) {
        const char *end=strchr(p,',');
        size_t n=end ? (size_t)(end-p) : strlen(p);
        match=n && !strncmp(name,p,n);
        p=end ? end+1 : p+n;
    }
    if (!match) return target;
    if (!code || used+96>capacity) {
        capacity=1<<20; used=0;
#ifdef _WIN32
        code=VirtualAlloc(NULL,capacity,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
#else
        code=mmap(NULL,capacity,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
#endif
    }
    TraceTarget *t=calloc(1,sizeof(*t));
    t->name=name;
    unsigned char *s=code+used, *o=s;
    /* push rdi,rsi,rdx,rcx,r8,r9,rax (rsp 16-aligned again); rcx=rdx; rdx=rsi; rsi=rdi; rdi=t;
       call trace_call; pop in reverse; jmp target (r11 is scratch at a call). */
    static const unsigned char push[]={0x57,0x56,0x52,0x51,0x41,0x50,0x41,0x51,0x50};
    memcpy(o,push,sizeof(push)); o+=sizeof(push);
    *o++=0x48; *o++=0x89; *o++=0xd1; /* mov rcx,rdx */
    *o++=0x48; *o++=0x89; *o++=0xf2; /* mov rdx,rsi */
    *o++=0x48; *o++=0x89; *o++=0xfe; /* mov rsi,rdi */
    *o++=0x48; *o++=0xbf; memcpy(o,&t,8); o+=8; /* mov rdi,t */
    uintptr_t fn=(uintptr_t)trace_call;
    *o++=0x48; *o++=0xb8; memcpy(o,&fn,8); o+=8; /* mov rax,trace_call */
    *o++=0xff; *o++=0xd0; /* call rax */
    static const unsigned char pop[]={0x58,0x41,0x59,0x41,0x58,0x59,0x5a,0x5e,0x5f};
    memcpy(o,pop,sizeof(pop)); o+=sizeof(pop);
    *o++=0x49; *o++=0xbb; memcpy(o,&target,8); o+=8; /* mov r11,target */
    *o++=0x41; *o++=0xff; *o++=0xe3; /* jmp r11 */
    used+=(size_t)((o-s+15)&~15);
    return (uintptr_t)s;
}
/* BB_HOOK=offset:length,... (diagnostics): at those guest offsets the first `length` bytes (whole
 * instructions, at least 5, no rip-relative ones) become a jump to a stub that logs the first two arguments,
 * the int each points to (when readable) and the return address, runs the moved bytes and jumps back. */
#ifdef _WIN32 /* The thread-sampling, FP-trap and watchpoint diagnostics below are Windows-only. */
static volatile LONG watch_hits;
/* LBPPC_PROFILE=start,seconds (diagnostics): from `start` seconds after launch, for `seconds`, every thread is
 * sampled about once a millisecond; samples in the image walk the guest frame-pointer chain. At the end, per thread
 * with samples: the call sites (return addresses, image offsets) by inclusive count, deepest frame first per line. */
typedef struct { DWORD tid; uint64_t samples; uint32_t nsites; uint64_t site[4096]; uint32_t hits[4096]; } ProfThread;
static void prof_add(ProfThread *t, uint64_t site) {
    for (uint32_t i=0;i<t->nsites;++i) if (t->site[i]==site) { ++t->hits[i]; return; }
    if (t->nsites<4096) { t->site[t->nsites]=site; t->hits[t->nsites++]=1; }
}
static DWORD WINAPI profile_threads(LPVOID arg) {
    (void)arg;
    const char *spec=getenv("LBPPC_PROFILE");
    char *e; unsigned start=(unsigned)strtoul(spec,&e,0), span=*e==',' ? (unsigned)strtoul(e+1,NULL,0) : 10;
    Sleep(start*1000);
    static ProfThread threads[64], waits[64]; int nthreads=0, nwaits=0;
    const uint64_t lo=(uint64_t)(uintptr_t)image, hi=lo+image_size_hint;
    fprintf(stderr,"PROFILE: sampling %u s\n",span);
    /* The process's threads are listed (and their handles opened) twice a second, not on every pass: listing
       and opening ~100 threads each time held sampling to about 12 passes a second. */
    static struct { DWORD tid; HANDLE handle; } known[256]; int nknown=0;
    ULONGLONG end=GetTickCount64()+span*1000ull, listed=0; uint64_t passes=0;
    while (GetTickCount64()<end) {
        ++passes;
        if (GetTickCount64()-listed>=500) {
            listed=GetTickCount64();
            for (int k=0;k<nknown;++k) CloseHandle(known[k].handle);
            nknown=0;
            HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
            THREADENTRY32 entry={.dwSize=sizeof(entry)};
            for (BOOL more=Thread32First(snapshot,&entry); more && nknown<256; more=Thread32Next(snapshot,&entry)) {
                if (entry.th32OwnerProcessID!=GetCurrentProcessId() || entry.th32ThreadID==GetCurrentThreadId()) continue;
                HANDLE h=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT,FALSE,entry.th32ThreadID);
                if (h) { known[nknown].tid=entry.th32ThreadID; known[nknown++].handle=h; }
            }
            CloseHandle(snapshot);
        }
        for (int k=0;k<nknown;++k) {
            HANDLE thread=known[k].handle;
            const DWORD tid=known[k].tid;
            if (SuspendThread(thread)!=(DWORD)-1) {
                CONTEXT c={.ContextFlags=CONTEXT_CONTROL|CONTEXT_INTEGER};
                /* LBPPC_PROFILE_HOST=1: also samples taken in the runtime (a guest loop around a host call): the
                   frame-pointer chain is followed through the runtime's frames into the guest's. */
                static int host_frames=-1;
                if (host_frames<0) host_frames=getenv("LBPPC_PROFILE_HOST")!=NULL;
                int in_image=0;
                if (host_frames && GetThreadContext(thread,&c) && (c.Rip<lo || c.Rip>=hi)) {
                    uint64_t rbp=c.Rbp;
                    for (int d=0; d<16 && rbp>c.Rsp && rbp-c.Rsp<(16u<<20); ++d) {
                        uint64_t frame[2]; SIZE_T got;
                        if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)rbp,frame,16,&got)) break;
                        if (frame[1]>=lo && frame[1]<hi) { in_image=1; break; }
                        if (frame[0]<=rbp) break;
                        rbp=frame[0];
                    }
                }
                /* LBPPC_PROFILE_WAIT=1: a sample outside the game's code (waiting in the runtime or in Windows,
                   where frame pointers are not kept) counts for the first game address found on the stack, the
                   game function that made the call. */
                static int wait_sites=-1;
                if (wait_sites<0) wait_sites=getenv("LBPPC_PROFILE_WAIT")!=NULL;
                if (wait_sites && !in_image && GetThreadContext(thread,&c) && (c.Rip<lo || c.Rip>=hi)) {
                    /* Windows' and the runtime's code have unwind tables: unwound frame by frame until the return
                       address is in the game's code (which has none). */
                    CONTEXT u=c;
                    uint64_t site=0;
                    for (int d=0; d<64; ++d) {
                        if (u.Rip>=lo && u.Rip<hi) { site=u.Rip; break; }
                        DWORD64 base=0;
                        PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry(u.Rip,&base,NULL);
                        if (!fn) { /* a leaf: the return address is on top */
                            if (IsBadReadPtr((void *)(uintptr_t)u.Rsp,8)) break;
                            u.Rip=*(DWORD64 *)(uintptr_t)u.Rsp; u.Rsp+=8;
                        } else {
                            PVOID data=NULL; DWORD64 frame=0;
                            RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,u.Rip,fn,&u,&data,&frame,NULL);
                        }
                        if (!u.Rip) break;
                    }
                    int wi=0;
                    while (wi<nwaits && waits[wi].tid!=tid) ++wi;
                    if (wi==nwaits && nwaits<64) { waits[nwaits].tid=tid; ++nwaits; }
                    if (wi<64) { ++waits[wi].samples; prof_add(&waits[wi],site ? site-lo : 0); }
                }
                if (GetThreadContext(thread,&c) && ((c.Rip>=lo && c.Rip<hi) || in_image)) {
                    int ti=0;
                    while (ti<nthreads && threads[ti].tid!=tid) ++ti;
                    if (ti==nthreads && nthreads<64) { threads[nthreads].tid=tid; ++nthreads; }
                    if (ti<64) {
                        ProfThread *t=&threads[ti];
                        ++t->samples;
                        if (c.Rip>=lo && c.Rip<hi) prof_add(t,c.Rip-lo);
                        uint64_t rbp=c.Rbp, seen[48]; int depth=0, host=!(c.Rip>=lo && c.Rip<hi);
                        while (depth<48 && rbp>c.Rsp && rbp-c.Rsp<(16u<<20)) {
                            uint64_t frame[2]; SIZE_T got;
                            if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)rbp,frame,16,&got)) break;
                            if (frame[1]<lo || frame[1]>=hi) {
                                if (!host || frame[0]<=rbp) break; /* runtime frames before the first guest one */
                                rbp=frame[0]; continue;
                            }
                            host=0;
                            int dup=0;
                            for (int k=0;k<depth;++k) dup|=seen[k]==frame[1];
                            seen[depth++]=frame[1];
                            if (!dup) prof_add(t,frame[1]-lo);
                            if (frame[0]<=rbp) break;
                            rbp=frame[0];
                        }
                    }
                }
                ResumeThread(thread);
            }
        }
        Sleep(1);
    }
    for (int k=0;k<nknown;++k) CloseHandle(known[k].handle);
    fprintf(stderr,"PROFILE: done, %llu passes, %d threads in the image (image %llx size %llx)\n",
            (unsigned long long)passes,nthreads,(unsigned long long)lo,(unsigned long long)image_size_hint);
    for (int ti=0;ti<nthreads;++ti) {
        ProfThread *t=&threads[ti];
        if (t->samples<5) continue;
        typedef HRESULT (WINAPI *GetDescription)(HANDLE,PWSTR *);
        GetDescription get=(GetDescription)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
        char name[96]="";
        HANDLE h=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,t->tid);
        PWSTR wide=NULL;
        if (h && get && SUCCEEDED(get(h,&wide)) && wide) {
            WideCharToMultiByte(CP_UTF8,0,wide,-1,name,sizeof(name),NULL,NULL);
            LocalFree(wide);
        }
        if (h) CloseHandle(h);
        fprintf(stderr,"PROFILE thread %lu '%s': %llu samples (%.1f%% of passes)\n",t->tid,name,
                (unsigned long long)t->samples,passes ? 100.0*t->samples/passes : 0.0);
        for (int shown=0;shown<60;++shown) {
            uint32_t best=0; int bi=-1;
            for (uint32_t i=0;i<t->nsites;++i) if (t->hits[i]>best) { best=t->hits[i]; bi=(int)i; }
            if (bi<0) break;
            fprintf(stderr,"  %5.1f%%  0x%llx\n",100.0*best/t->samples,(unsigned long long)t->site[bi]);
            t->hits[bi]=0;
        }
    }
    for (int wi=0;wi<nwaits;++wi) {
        ProfThread *w=&waits[wi];
        if (w->samples<20) continue;
        fprintf(stderr,"PROFILE thread %lu outside the game's code: %llu samples (%.1f%% of passes), called from\n",
                w->tid,(unsigned long long)w->samples,passes ? 100.0*w->samples/passes : 0.0);
        for (int shown=0;shown<12;++shown) {
            uint32_t best=0; int bi=-1;
            for (uint32_t i=0;i<w->nsites;++i) if (w->hits[i]>best) { best=w->hits[i]; bi=(int)i; }
            if (bi<0) break;
            fprintf(stderr,"  %5.1f%%  0x%llx\n",100.0*best/w->samples,(unsigned long long)w->site[bi]);
            w->hits[bi]=0;
        }
    }
    return 0;
}
/* LBPPC_FPTRAP=seconds (diagnostics): after that delay, the SSE invalid-operation and divide-by-zero exceptions are
 * unmasked on every thread, again every 100 ms; vectored_fault logs each instruction that raises one (once per
 * site), masks them on that thread and lets the instruction run again (its usual NaN or infinity). */
/* LBPPC_FPTRAP_DENORMAL=1 (#43 E3): also the denormal-operand and underflow exceptions. */
static DWORD fptrap_masks(void) {
    static int denormal=-1;
    if (denormal<0) denormal=getenv("LBPPC_FPTRAP_DENORMAL") && getenv("LBPPC_FPTRAP_DENORMAL")[0]=='1';
    return denormal ? 0xb80 : 0x280;
}
static DWORD WINAPI fptrap_threads(LPVOID arg) {
    Sleep((DWORD)(uintptr_t)arg*1000);
    fputs("FPTRAP: armed\n",stderr);
    for (;;) {
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
        THREADENTRY32 entry={.dwSize=sizeof(entry)};
        for (BOOL more=Thread32First(snapshot,&entry); more; more=Thread32Next(snapshot,&entry)) {
            if (entry.th32OwnerProcessID!=GetCurrentProcessId() || entry.th32ThreadID==GetCurrentThreadId()) continue;
            HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_SET_CONTEXT,FALSE,entry.th32ThreadID);
            if (!thread) continue;
            if (SuspendThread(thread)!=(DWORD)-1) {
                CONTEXT c={.ContextFlags=CONTEXT_CONTROL|CONTEXT_FLOATING_POINT};
                if (GetThreadContext(thread,&c) && (c.MxCsr&fptrap_masks())) {
                    c.MxCsr&=~(DWORD)(fptrap_masks()|0x3f); c.FltSave.MxCsr=c.MxCsr;
                    static unsigned armed;
                    if (SetThreadContext(thread,&c) && ++armed<=3) {
                        CONTEXT v={.ContextFlags=CONTEXT_FLOATING_POINT};
                        GetThreadContext(thread,&v);
                        fprintf(stderr,"FPTRAP: thread %lu mxcsr now %08lx\n",entry.th32ThreadID,(unsigned long)v.MxCsr);
                    }
                }
                ResumeThread(thread);
            }
            CloseHandle(thread);
        }
        CloseHandle(snapshot);
        Sleep(100);
    }
    return 0;
}
/* LBPPC_MXCSR_CENSUS=seconds (diagnostics, #43 E2): after that delay and again 30 s later, counts this process's
 * threads by MXCSR control bits (status flags left out) and x87 control word. */
static DWORD WINAPI mxcsr_census(LPVOID arg) {
    Sleep((DWORD)(uintptr_t)arg*1000);
    for (int round=0; round<2; ++round, Sleep(30000)) {
        unsigned values[16][3]={{0}}; int nvalues=0;
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
        THREADENTRY32 entry={.dwSize=sizeof(entry)};
        for (BOOL more=Thread32First(snapshot,&entry); more; more=Thread32Next(snapshot,&entry)) {
            if (entry.th32OwnerProcessID!=GetCurrentProcessId() || entry.th32ThreadID==GetCurrentThreadId()) continue;
            HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT,FALSE,entry.th32ThreadID);
            if (!thread) continue;
            if (SuspendThread(thread)!=(DWORD)-1) {
                CONTEXT c={.ContextFlags=CONTEXT_FLOATING_POINT};
                if (GetThreadContext(thread,&c)) {
                    const unsigned m=(unsigned)c.MxCsr&0xffc0u, w=c.FltSave.ControlWord;
                    int i=0;
                    while (i<nvalues && (values[i][0]!=m || values[i][1]!=w)) ++i;
                    if (i==nvalues && nvalues<16) { values[i][0]=m; values[i][1]=w; values[i][2]=0; ++nvalues; }
                    if (i<16) ++values[i][2];
                }
                ResumeThread(thread);
            }
            CloseHandle(thread);
        }
        CloseHandle(snapshot);
        for (int i=0;i<nvalues;++i)
            fprintf(stderr,"MXCSR census %d: mxcsr %#06x x87 %#06x threads %u\n",round,values[i][0],values[i][1],values[i][2]);
    }
    return 0;
}
static void describe_address(char *out, size_t size, uintptr_t address);
static int fptrap_report(EXCEPTION_POINTERS *info) {
    static uintptr_t sites[1024]; static unsigned hits[1024]; static unsigned char learnt[1024]; static long nsites;
    CONTEXT *c=info->ContextRecord;
    uintptr_t rip=(uintptr_t)c->Rip;
    /* Sites are learnt silently while lbppc_nan_armed is 0 and LBPPC_FPTRAP_LEARN=1 (it was LBPPC_UNCAP_TRIGGER's
       30 FPS phase, removed in merge step X1); else every new one prints, with the guest return addresses. */
    extern volatile int lbppc_nan_armed;
    const int learning=getenv("LBPPC_FPTRAP_LEARN") && !lbppc_nan_armed;
    long i;
    for (i=0;i<nsites && sites[i]!=rip;++i) {}
    if (i==nsites && nsites<1024) { sites[i]=rip; nsites=i+1; hits[i]=0; learnt[i]=(unsigned char)learning; }
    if (i<1024 && !learnt[i] && ++hits[i]<=2) {
        char where[MAX_PATH+64], line[768];
        describe_address(where,sizeof(where),rip);
        int n=snprintf(line,sizeof(line),"FPTRAP %08lx at %s (hit %u, thread %lu) mxcsr %08lx xmm0 %08x xmm1 %08x xmm2 %08x",
                       info->ExceptionRecord->ExceptionCode,where,hits[i],GetCurrentThreadId(),(unsigned long)c->MxCsr,
                       *(unsigned *)&c->Xmm0,*(unsigned *)&c->Xmm1,*(unsigned *)&c->Xmm2);
        const uint64_t *sp=(const uint64_t *)(uintptr_t)c->Rsp;
        for (int k=0,found=0; k<512 && found<6 && n<(int)sizeof(line)-24; ++k) {
            uint64_t v; SIZE_T got;
            if (!ReadProcessMemory(GetCurrentProcess(),sp+k,&v,8,&got)) break;
            if (image && v-(uintptr_t)image<image_size_hint) { n+=snprintf(line+n,sizeof(line)-n," g%llx",(unsigned long long)(v-(uintptr_t)image)); ++found; }
        }
        line[n++]='\n';
        DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)n,&w,NULL);
    }
    c->MxCsr|=fptrap_masks(); c->FltSave.MxCsr=c->MxCsr;
    return 1;
}
/* BB_WATCH_ADDR=address: hardware write watchpoints on its first 32 bytes (four 8-byte slots) on every
 * thread, re-applied every 50 ms for new threads; each write is logged (vectored_fault, first 40). */
#endif
static uint64_t watch_address;
/* lbppc diagnostics (#43): the GPU side moves the watch (BB_WATCH_ADDR=0) to an address it learns at run time. */
void lbppc_watch_set(uint64_t address) { watch_address=address; }
#ifdef _WIN32
/* ...and a page trap: the range is made inaccessible; vectored_fault names the first access and opens it again. */
static volatile uintptr_t read_trap_lo, read_trap_hi;
static volatile LONG read_trap_hits;
/* LBPPC_READ_TRAP_EXACT=1 (#43 E6): the trap stays armed. Each access to the pages is let through by one single
 * step and the pages are closed again; only accesses inside the exact range are named, by distinct instruction
 * (first 16, with module offset), with a count of accesses in and outside the range every 2000 faults. */
static volatile uintptr_t read_trap_exact_lo, read_trap_exact_hi;
static volatile LONG read_trap_faults;
static __thread int read_trap_rearm;
static int read_trap_exact(void) {
    static int on=-1;
    if (on<0) on=getenv("LBPPC_READ_TRAP_EXACT") && getenv("LBPPC_READ_TRAP_EXACT")[0]=='1';
    return on;
}
void lbppc_read_trap_set(uint64_t address, uint64_t size) {
    DWORD old;
    if (read_trap_exact() && read_trap_hi)
        VirtualProtect((void *)read_trap_lo,(SIZE_T)(read_trap_hi-read_trap_lo),PAGE_READWRITE,&old);
    read_trap_exact_lo=(uintptr_t)address; read_trap_exact_hi=(uintptr_t)(address+size);
    read_trap_faults=0;
    read_trap_lo=(uintptr_t)address&~(uintptr_t)4095;
    read_trap_hi=((uintptr_t)(address+size)+4095)&~(uintptr_t)4095;
    VirtualProtect((void *)read_trap_lo,(SIZE_T)(read_trap_hi-read_trap_lo),PAGE_NOACCESS,&old);
}
/* lbppc diagnostics (#43): LBPPC_TRAP_RANGE=address:size[:seconds] (with LBPPC_READ_TRAP_EXACT=1): that guest range
 * is trapped from `seconds` (default 60) after start and re-armed every 10 s, so each distinct instruction that
 * reads or writes it is named once, with the image addresses on its stack. */
static DWORD WINAPI trap_range_thread(LPVOID arg) {
    (void)arg;
    char *e=(char *)getenv("LBPPC_TRAP_RANGE");
    const uint64_t address=strtoull(e,&e,0);
    const uint64_t size=*e==':' ? strtoull(e+1,&e,0) : 0;
    const unsigned long seconds=*e==':' ? strtoul(e+1,NULL,0) : 60;
    if (!address || !size) return 0;
    Sleep((DWORD)seconds*1000);
    for (;;) { lbppc_read_trap_set(address,size); Sleep(10000); }
    return 0;
}
#else
void lbppc_read_trap_set(uint64_t address, uint64_t size) { (void)address; (void)size; }
#endif
#ifdef _WIN32
static DWORD WINAPI watch_all_threads(LPVOID arg) {
    (void)arg;
    /* BB_WATCH_DELAY=seconds: armed only after that long. */
    if (getenv("BB_WATCH_DELAY")) Sleep((DWORD)strtoul(getenv("BB_WATCH_DELAY"),NULL,0)*1000);
    for (;;) {
        /* BB_WATCH_IMAGE=offset: the watched address is that image offset (the image's base differs between runs). */
        if (getenv("BB_WATCH_IMAGE")) {
            if (!image) { Sleep(50); continue; }
            watch_address=(uint64_t)(uintptr_t)image+strtoull(getenv("BB_WATCH_IMAGE"),NULL,0);
        }
        /* Each thread is stopped only when it is new or the address changed: stopping every thread 20 times a second
           changed the game's timing enough to hide a race being watched for. */
        enum { ARMED_MAX=1024 };
        static struct { DWORD tid; uint64_t address; } armed[ARMED_MAX];
        static int armed_count;
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
        THREADENTRY32 entry={.dwSize=sizeof(entry)};
        for (BOOL more=Thread32First(snapshot,&entry); more; more=Thread32Next(snapshot,&entry)) {
            if (entry.th32OwnerProcessID!=GetCurrentProcessId() || entry.th32ThreadID==GetCurrentThreadId()) continue;
            int at=0;
            while (at<armed_count && armed[at].tid!=entry.th32ThreadID) ++at;
            if (at<armed_count && armed[at].address==watch_address) continue;
            if (at==armed_count && armed_count<ARMED_MAX) armed[armed_count++].tid=entry.th32ThreadID;
            if (at<armed_count) armed[at].address=watch_address;
            HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_SET_CONTEXT,FALSE,entry.th32ThreadID);
            if (!thread) continue;
            if (SuspendThread(thread)!=(DWORD)-1) {
                CONTEXT c={.ContextFlags=CONTEXT_DEBUG_REGISTERS};
                if (GetThreadContext(thread,&c) && c.Dr0!=watch_address) {
                    c.Dr0=watch_address; c.Dr1=watch_address+8; c.Dr2=watch_address+16; c.Dr3=watch_address+24;
                    /* BB_WATCH_ADDR2=address: the last two slots watch its first 16 bytes instead (two buffers). */
                    static uint64_t second=1;
                    if (second==1) second=getenv("BB_WATCH_ADDR2") ? strtoull(getenv("BB_WATCH_ADDR2"),NULL,0) : 0;
                    if (second) { c.Dr2=second; c.Dr3=second+8; }
                    /* L0-L3, each: break on write (01), 8 bytes (10); BB_WATCH_RW=1: on reads too (11). */
                    static int rw=-1;
                    if (rw<0) rw=getenv("BB_WATCH_RW")!=NULL;
                    const unsigned slot=rw ? 0xbu : 0x9u;
                    c.Dr7=0x55 | (slot<<16) | (slot<<20) | (slot<<24) | (slot<<28);
                    SetThreadContext(thread,&c);
                }
                ResumeThread(thread);
            }
            CloseHandle(thread);
        }
        CloseHandle(snapshot);
        Sleep(50);
    }
    return 0;
}
#endif
/* BB_WATCH=offset (with BB_HOOK at the same function): a hardware watchpoint on the 8 bytes at entry rsp -
 * offset (a stack canary slot: entry rsp - 0x38 for push rbp + canary at rbp-0x30), reporting every write. */
static void watch_slot(uint64_t entry_rsp) {
#ifndef _WIN32
    (void)entry_rsp; /* hardware watchpoints: Windows only */
#else
    const char *spec=getenv("BB_WATCH");
    if (!spec) return;
    CONTEXT c={.ContextFlags=CONTEXT_DEBUG_REGISTERS};
    c.Dr0=entry_rsp-strtoull(spec,NULL,0);
    c.Dr7=1 | (1u<<16) | (2u<<18); /* L0, break on write, 8 bytes */
    SetThreadContext(GetCurrentThread(),&c);
    char line[96];
    int n=snprintf(line,sizeof(line),"WATCH %p (thread %lu)\n",(void *)(uintptr_t)c.Dr0,GetCurrentThreadId());
    DWORD written;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)n,&written,NULL);
#endif
}
/* lbppc: LBP3's online sync check. Every 60 world frames each game hashes its players' matrices (0x1acaa0: world+0x120,
 * up to 4 players, ->8 ->0x40 ->0x10, matrix at +0x40) and sends frame and hash to the others (0x256cc0); the receiver
 * (0x269eb0) compares it with its own record of that frame and ends the game on a difference. Both are logged, to
 * compare the two players' logs. LBPPC_DIVERGE_KICK=0 (diagnostics) keeps the game going after a difference, with the
 * flag at +0x5e8 the game has for this, so that a test collects more than one. */
enum { SYNC_SEND_SITE=0x256d9a, SYNC_RECEIVE_SITE=0x269ed6 };
typedef struct { unsigned char id[0x24]; uint32_t where_a, where_b, frame, hash, session; } SyncRecord;
static volatile uint64_t sync_last_frame; /* the world frame of the last sync check (net log) */
/* lbppc: co-op freeze tracking (#7, the softlock after returning to the pod). Each world checks every 2 s; when ours
 * stops checking, or nothing comes from the others, while two or more are playing, a "Sync: WATCH" line says so (and
 * again when it recovers), with how long, the last frames and the session, so both players' logs can be lined up at
 * the moment one world froze. Logging only: the game's behaviour is unchanged. A loading screen pauses checks too,
 * so a WATCH line followed by recovery within seconds is a level change, not a freeze. */
static volatile int64_t sync_send_ms, sync_receive_ms;
static volatile uint32_t sync_players, sync_session, sync_received_frame;
static int64_t sync_now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (int64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
static void *sync_watchdog(void *arg) {
    (void)arg;
    enum { QUIET_MS=6000 };
    int ours_quiet=0, theirs_quiet=0;
    for (;;) {
        struct timespec pause={2,0};
        nanosleep(&pause,NULL);
        const int64_t now=sync_now_ms(), sent=sync_send_ms, received=sync_receive_ms;
        if (sync_players<2) { ours_quiet=theirs_quiet=0; continue; }
        const int64_t ours=now-sent, theirs=received ? now-received : 0;
        if (ours>QUIET_MS && !ours_quiet) {
            ours_quiet=1;
            printf("Sync: WATCH this game has made no sync check for %.1f s (last frame %llu, session %u, %u players): "
                   "its world may be frozen\n",(double)ours/1000.0,(unsigned long long)sync_last_frame,sync_session,
                   sync_players);
        } else if (ours<=QUIET_MS && ours_quiet) {
            ours_quiet=0;
            printf("Sync: WATCH this game's checks resumed (frame %llu)\n",(unsigned long long)sync_last_frame);
        }
        if (received && theirs>QUIET_MS && !theirs_quiet) {
            theirs_quiet=1;
            printf("Sync: WATCH nothing from the other player(s) for %.1f s (last received frame %u, session %u)\n",
                   (double)theirs/1000.0,sync_received_frame,sync_session);
        } else if (theirs<=QUIET_MS && theirs_quiet) {
            theirs_quiet=0;
            printf("Sync: WATCH the other player(s) are checking again (frame %u)\n",sync_received_frame);
        }
        fflush(stdout);
    }
    return NULL;
}
static void sync_log_send(uint64_t world, uint64_t frame) {
    sync_last_frame=frame;
    sync_send_ms=sync_now_ms();
    static int watching;
    if (!watching) {
        watching=1;
        pthread_t thread;
        if (!pthread_create(&thread,NULL,sync_watchdog,NULL)) pthread_detach(thread);
    }
    const uint32_t count=*(uint32_t *)(uintptr_t)(world+0x128);
    sync_players=count;
    const uint64_t *players=*(const uint64_t **)(uintptr_t)(world+0x120);
    printf("Sync: frame %llu, %u players\n",(unsigned long long)frame,count);
    for (uint32_t i=0;i<count && i<4;++i) {
        uint64_t p=*(uint64_t *)(uintptr_t)(players[i]+8);
        p=*(uint64_t *)(uintptr_t)(p+0x40);
        p=*(uint64_t *)(uintptr_t)(p+0x10);
        const uint32_t *m=(const uint32_t *)(uintptr_t)(p+0x40);
        const float *f=(const float *)m;
        printf("Sync:  player %u at %.6f %.6f %.6f;",i,(double)f[12],(double)f[13],(double)f[14]);
        for (int k=0;k<16;++k) printf(" %08x",m[k]);
        printf("\n");
    }
}
/* lbppc: the game ends the session on the first difference. One right after a level change can be a moment where the
 * worlds aren't aligned yet, so it takes SYNC_DIFFERENCES_TO_END checks in a row that differ (one every 2 s). Worlds that
 * have really split keep differing and end the session as before. Counted per check (frame), not per message: each game
 * also receives a report holding its own state, which always matches, and counting that as "match again" kept two split
 * worlds frozen in one session (2026-11-11). A check counts as matching only once a later check arrives with no
 * difference at it. Returns the flag the game reads: nonzero carries on past a difference. */
enum { SYNC_DIFFERENCES_TO_END=3 };
typedef struct { unsigned differences; int set_flag; unsigned frame; int frame_seen, frame_differs; } SyncTolerance;
/* outcome: 1 the same frame differs, 0 it matches, -1 no record of that frame yet. */
static unsigned char sync_tolerance_step(SyncTolerance *t, int outcome, unsigned char flag, unsigned frame) {
    if (outcome<0) return flag;
    if (!t->frame_seen || frame!=t->frame) {
        /* A new check: the last one, if nothing differed at it, means the worlds match again. */
        if (t->frame_seen && !t->frame_differs && t->differences) {
            printf("Sync: worlds match again after %u difference(s), at frame %u\n",t->differences,t->frame);
            t->differences=0;
            if (t->set_flag) { flag=0; t->set_flag=0; }
        }
        t->frame=frame; t->frame_seen=1; t->frame_differs=0;
    }
    if (outcome>0) {
        if (!t->frame_differs) {
            t->frame_differs=1;
            ++t->differences;
            printf("Sync: DIFFERENCE %u of %u at frame %u\n",t->differences,(unsigned)SYNC_DIFFERENCES_TO_END,frame);
            if (t->differences>=SYNC_DIFFERENCES_TO_END)
                printf("Sync: worlds still differ after %u checks, ending the session\n",t->differences);
        }
        if (t->differences<SYNC_DIFFERENCES_TO_END) {
            if (!flag) { flag=1; t->set_flag=1; }
        } else if (t->set_flag) { flag=0; t->set_flag=0; }
    }
    return flag;
}
static void sync_log_receive(uint64_t game, const SyncRecord *message) {
    static int kick=-1;
    static SyncTolerance tolerance;
    sync_receive_ms=sync_now_ms();
    sync_received_frame=message->frame;
    sync_session=*(uint32_t *)(uintptr_t)(game+0x564);
    if (kick<0) { const char *v=getenv("LBPPC_DIVERGE_KICK"); kick=!(v && v[0]=='0'); }
    if (!kick) *(unsigned char *)(uintptr_t)(game+0x5e8)=1;
    else {
        /* As the game compares (0x269f10): the same frame, player and place, in this session. */
        const SyncRecord *records=*(const SyncRecord **)(uintptr_t)(game+0x550);
        const uint32_t records_count=*(uint32_t *)(uintptr_t)(game+0x558), session=*(uint32_t *)(uintptr_t)(game+0x564);
        static uint32_t last_session;
        if (session!=last_session) { tolerance=(SyncTolerance){0}; last_session=session; }
        int outcome=-1;
        if (!message->session || !session || message->session==session)
            for (uint32_t i=0;i<records_count && records;++i)
                if (records[i].frame==message->frame && !strncmp((const char *)records[i].id,(const char *)message->id,16) &&
                    records[i].where_a==message->where_a && records[i].where_b==message->where_b)
                    outcome=records[i].hash!=message->hash;
        unsigned char *flag=(unsigned char *)(uintptr_t)(game+0x5e8);
        *flag=sync_tolerance_step(&tolerance,outcome,*flag,message->frame);
    }
    printf("Sync: received frame %u hash %08x (where %x %x, session %u, id %.16s); ours:",message->frame,message->hash,
           message->where_a,message->where_b,message->session,(const char *)message->id);
    const SyncRecord *held=*(const SyncRecord **)(uintptr_t)(game+0x550);
    const uint32_t count=*(uint32_t *)(uintptr_t)(game+0x558);
    for (uint32_t i=0;i<count && held;++i)
        printf(" frame %u hash %08x%s",held[i].frame,held[i].hash,held[i].frame==message->frame ? (held[i].hash==message->hash ? " (same)" : " (DIFFERENT)") : "");
    printf("\n");
}
/* lbppc: LBPPC_POS_LOG=1 (test): at each world update (0x254450, the game in rdi) every player's position, how far
 * it moved since the last update and the real time between the two, to tell a jump in the simulation from a jump in
 * timing. The world is found from the game as the sync check finds it (0x256ce6-0x256d4c); read through
 * ReadProcessMemory, as the game may not hold a world yet. */
enum { WORLD_UPDATE=0x254450 };
static int read_guest(uint64_t address,void *out,size_t size) {
    SIZE_T read=0;
    return ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)address,out,size,&read) && read==size;
}
static uint64_t world_of(uint64_t game) {
    uint64_t object=0, handle=0, bits18=0, bits20=0, base=0, world=0;
    uint32_t bits28=0;
    unsigned char kind=0;
    if (!read_guest(game+0x70,&object,8) || !object || !read_guest(object+0x45,&kind,1) || (kind&0xfe)!=4) return 0;
    if (!read_guest(object+0x68,&handle,8) || !handle) return 0;
    if (!read_guest(handle+0x18,&bits18,8) || !read_guest(handle+0x20,&bits20,8) || !read_guest(handle+0x28,&bits28,4) ||
        !read_guest(handle+0x50,&base,8)) return 0;
    if (!(bits18&4)) return 0;
    const uint64_t slot=(bits28&2) ? handle+0x58+(bits20&0xc)*2 : base+0x10;
    return read_guest(slot,&world,8) ? world : 0;
}
static void position_log(uint64_t game) {
    const uint64_t world=world_of(game);
    if (!world) return;
    static float last[4][3], last_step[4];
    static int have[4];
    static LARGE_INTEGER previous, hz;
    static unsigned long long step;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!hz.QuadPart) QueryPerformanceFrequency(&hz);
    const double ms=previous.QuadPart ? (double)(now.QuadPart-previous.QuadPart)*1000.0/(double)hz.QuadPart : 0.0;
    previous=now;
    ++step;
    /* The pad (player 0's controller): buttons held at any read since the last step, and the left stick. */
    extern uint32_t runtime_pad_buttons_seen;
    extern uint8_t runtime_pad_left_stick[2];
    const uint32_t buttons=__atomic_exchange_n(&runtime_pad_buttons_seen,0,__ATOMIC_RELAXED);
    const uint8_t stick[2]={runtime_pad_left_stick[0],runtime_pad_left_stick[1]};
    uint32_t count=0;
    uint64_t players=0;
    if (!read_guest(world+0x128,&count,4) || !read_guest(world+0x120,&players,8) || !count || count>4) return;
    for (uint32_t i=0;i<count;++i) {
        uint64_t p=0;
        float f[3];
        if (!read_guest(players+8*i,&p,8) || !read_guest(p+8,&p,8) || !read_guest(p+0x40,&p,8) || !read_guest(p+0x10,&p,8) ||
            !read_guest(p+0x40+12*4,f,sizeof(f))) continue;
        const float dx=f[0]-last[i][0], dy=f[1]-last[i][1], dz=f[2]-last[i][2];
        const float moved=have[i] ? sqrtf(dx*dx+dy*dy+dz*dz) : 0.0f;
        /* A jump: a step over 30 units and three times the one before (a fall speeds up gradually). */
        printf("Pos: step %llu, %.1f ms, player %u at %.1f %.1f %.1f, moved %.1f %.1f %.1f; pad 0x%x, stick %d %d%s\n",step,ms,
               i,(double)f[0],(double)f[1],(double)f[2],have[i] ? (double)dx : 0.0,have[i] ? (double)dy : 0.0,
               have[i] ? (double)dz : 0.0,buttons,stick[0]-128,stick[1]-128,moved>30.0f && moved>3.0f*last_step[i] ? " JUMP" : "");
        last_step[i]=moved;
        memcpy(last[i],f,sizeof(f));
        have[i]=1;
        if (i==0) {
            /* For LBPPC_DRAWPOS (gpu/shadps4/video_core/buffer_cache/lbppc_drawpos.h): the entry, then the head. */
            struct drawpos_entry { uint64_t step; float p[3]; };
            extern struct drawpos_entry lbppc_drawpos_ring[16];
            extern uint64_t lbppc_drawpos_head;
            struct drawpos_entry *e=&lbppc_drawpos_ring[step%16];
            __atomic_store_n(&e->step,0,__ATOMIC_RELEASE);
            memcpy(e->p,f,sizeof(f));
            __atomic_store_n(&e->step,(uint64_t)step,__ATOMIC_RELEASE);
            __atomic_store_n(&lbppc_drawpos_head,(uint64_t)step,__ATOMIC_RELEASE);
        }
    }
}
/* lbppc: an SPU job in spu.prx (0x8f30) sorts a draw list: float sort keys with u32 values, sorted in place by
 * 0x4a60 (a sorting network of vcmpltps). The lists reaching the sort (0x9475: keys in r14, values in r15, count in
 * r12d) are already multiples of 32 and hold FLT_MAX fill entries among the real ones, not only at the end, with
 * one of two values: 0x1000xxxx, and 0x0fffffff (about 11 a list, never paired); no 1e20 key and no 0x66666666
 * value is in them there. The real values are shape indices, two markers per shape: the flag 0x8000 set on the
 * start, clear on the end (the job at spu.prx 0x66680 links on the start and unlinks on the end). After the sort
 * returns, the 1e20 / 0x66666666 padding is written by position (0x9500-0x951e, 0x9540-0x9556) up to the count
 * rounded up to 32. A real entry whose key is at or above 1e20 (finite, +infinity, or after a NaN has broken the
 * network's order, since a comparison with NaN is false) ends up with that padding in its place, or a fill entry
 * does: the render preparation (0x2a972e) and the job at spu.prx 0x668ff then use 0x66666666 or 0x1000xxxx as an
 * index and fault. The guard (p31d_sort_guard.h) therefore keeps every real key below 1e20 (keys >= 1e19 are
 * clamped to 1e19, an end marker to the next float; a NaN goes next to its partner marker) and tells fill entries
 * by the value (a FLT_MAX key left alone, any other key at or above 1e19 set back to FLT_MAX). The old guard made
 * a NaN key the largest float below FLT_MAX, which is above 1e20, and did not touch a finite key >= 1e20 or
 * +infinity: both still fault. It logs what it changes ("Sort: NaN key", "big key", "fill key", at most 40 of each)
 * and every 5 s, when it ran, a "Sort: totals" line. Shown by injection in the render pipeline's P3.1d (2026-11-19).
 * Off by default: LBPPC_SORT_KEYS_FIX=1 turns it on (as before, LBPPC_SIM_DIVIDE also does unless
 * LBPPC_SORT_KEYS_FIX=0). Off, the site is not hooked and none of this runs. */
enum { SORT_KEYS_SITE=0x16c9475 };
/* lbppc: the NaN keys' source. spu.prx's sweep job (0x95b0) reads each collision shape's 2D bounds (record fields
 * 0x18-0x2c, record in rax at 0xa145) into sort keys; on frames without a world step some shapes' bounds are still
 * unset (NaN). Each NaN bound becomes 0 there, so the keys stay numbers and the sort stays whole.
 * LBPPC_SHAPE_FIX=1, or with LBPPC_SIM_DIVIDE. */
enum { SHAPE_SITE=0x16ca145 };
static void shape_fix(uint64_t record) {
    uint32_t *f=(uint32_t *)(uintptr_t)(record+0x18);
    int fixed=0;
    for (int k=0;k<6;++k) if ((f[k]&0x7fffffffu)>0x7f800000u) { f[k]=0; fixed=1; }
    static volatile LONG shown;
    if (fixed && InterlockedIncrement(&shown)<=12) printf("Shape: unset bounds in record %p set to 0\n",(void *)(uintptr_t)record);
}
static volatile LONG sort_lines[3];
static void sort_line(void *ctx,int kind,uint32_t i,uint32_t n,uint32_t was,uint32_t value,uint32_t now) {
    (void)ctx;
    if (InterlockedIncrement(&sort_lines[kind])>40) return; /* the first 40 of each kind; the totals count the rest */
    if (kind==P31D_LINE_NAN)
        printf("Sort: NaN key %u of %u (value 0x%x, was 0x%08x) -> 0x%08x\n",i,n,value,was,now);
    else if (kind==P31D_LINE_BIG)
        printf("Sort: big key %u of %u (key 0x%08x%s, value 0x%x) -> 0x%08x\n",i,n,was,
               was==P31D_INF ? " +inf" : was==P31D_FLT_MAX ? " FLT_MAX" : "",value,now);
    else printf("Sort: fill key %u of %u (key 0x%08x, value 0x%x) -> FLT_MAX\n",i,n,was,value);
}
static volatile LONG64 sort_lists, sort_next_totals;
static volatile LONG sort_total[16];
/* noinline: hook_log, which every hook goes through, keeps its own small frame */
static __attribute__((noinline)) void sort_keys_fix(uint64_t keys,uint64_t values,uint32_t count) {
    uint32_t *key=(uint32_t *)(uintptr_t)keys;
    const uint32_t *value=(const uint32_t *)(uintptr_t)values;
    P31dSortCounts c={0};
    p31d_sort_rule(key,value,count,1,&c,sort_line,NULL);
    InterlockedIncrement64(&sort_lists);
    const uint32_t add[16]={c.nan,c.big_finite,c.big_inf,c.big_max,c.low,c.fill,c.padding_values,c.unpaired,c.pairs,
                            c.end_clear_larger,c.census_skipped,c.big_max_most,c.unpaired_most,c.fill_1000,
                            c.fill_0fff,c.unpaired_max};
    for (int k=0;k<16;++k) if (add[k] && (k<11 || k>12)) InterlockedAdd(&sort_total[k],(LONG)add[k]);
    for (int k=11;k<13;++k) /* the most in one list */
        for (LONG old=sort_total[k];(LONG)add[k]>old;old=sort_total[k])
            if (InterlockedCompareExchange(&sort_total[k],(LONG)add[k],old)==old) break;
    /* at most once in 5 s (the list count changes on every call) */
    const LONG64 now=(LONG64)GetTickCount64(), next=sort_next_totals;
    if (now<next || InterlockedCompareExchange64(&sort_next_totals,now+5000,next)!=next) return;
    LONG t[16];
    for (int k=0;k<16;++k) t[k]=sort_total[k];
    printf("Sort: totals: lists %lld, NaN %ld, big %ld (finite %ld, +inf %ld, FLT_MAX with a real value %ld, most in one "
           "list %ld), low %ld, fill 0x1000xxxx %ld, fill 0x0fffffff %ld, fill changed %ld, unpaired %ld (most in one "
           "list %ld, with a FLT_MAX key %ld), end marker = flag %s (%ld of %ld pairs), padding values %ld, census "
           "skipped %ld\n",(long long)sort_lists,t[0],t[1]+t[2]+t[3],t[1],t[2],t[3],t[11],t[4],t[13],t[14],t[5],
           t[7],t[12],t[15],2*t[9]>=t[8] ? "clear" : "set",2*t[9]>=t[8] ? t[9] : t[8]-t[9],t[8],t[6],t[10]);
}
static ABI void hook_log(uint64_t offset, uint64_t a, uint64_t b, uint64_t slot, uint64_t c, uint64_t *frame) {
    /* frame: the stub's saved registers, below its rbp: flags, rax rcx rdx rsi rdi r8-r11 rbx r12-r15. */
    if (offset==WORLD_UPDATE) { position_log(frame[-6]); return; }
    if (offset==SORT_KEYS_SITE) { sort_keys_fix(frame[-14],frame[-15],(uint32_t)frame[-12]); return; }
    if (offset==SHAPE_SITE) { shape_fix(frame[-2]); return; }
    if (offset==SYNC_SEND_SITE) { sync_log_send(frame[-11],frame[-14]); return; }
    if (offset==SYNC_RECEIVE_SITE) { sync_log_receive(frame[-14],(const SyncRecord *)(uintptr_t)frame[-15]); return; }
    uint64_t rax=frame[-2];
    /* BB_HOOK_RET_SLOT=n: the return address is n slots up (a hook in an epilogue, before its pops). */
    static long ret_slot=-1;
    if (ret_slot<0) ret_slot=getenv("BB_HOOK_RET_SLOT") ? strtol(getenv("BB_HOOK_RET_SLOT"),NULL,0) : 0;
    uint64_t ret=*(uint64_t *)(uintptr_t)(slot+8*(uint64_t)ret_slot);
    watch_slot(slot);
    /* BB_HOOK_SLEEP_US=n (test): every hit sleeps n microseconds first (timing experiments). */
    static long sleep_us=-1;
    if (sleep_us<0) sleep_us=getenv("BB_HOOK_SLEEP_US") ? strtol(getenv("BB_HOOK_SLEEP_US"),NULL,0) : 0;
    if (sleep_us>0) {
        LARGE_INTEGER f, s, n; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&s);
        if (sleep_us>=2000) Sleep((DWORD)(sleep_us/1000));
        else do { YieldProcessor(); QueryPerformanceCounter(&n); } while ((n.QuadPart-s.QuadPart)*1000000/f.QuadPart<sleep_us);
        if (getenv("BB_HOOK_QUIET")) return;
    }
    /* BB_HOOK_RANGE=lo:hi: only calls with one of the first three arguments in [lo, hi). */
    static uint64_t range_lo, range_hi;
    static int range_read;
    if (!range_read) {
        const char *r=getenv("BB_HOOK_RANGE");
        if (r) { char *end; range_lo=strtoull(r,&end,0); range_hi=*end==':' ? strtoull(end+1,NULL,0) : 0; }
        range_read=1;
    }
    if (range_hi && !((a>=range_lo && a<range_hi) || (b>=range_lo && b<range_hi) || (c>=range_lo && c<range_hi) ||
                      (rax>=range_lo && rax<range_hi))) return;
    /* BB_HOOK_FILTER=reg,offset,lo,hi (saved-register slot as in BB_HOOK_ARRAY: rax=1 ... rbx=10 ... r15=14,
       rbp=-1 for the stub's frame pointer, i.e. the guest rbp): only events where the qword at reg+offset is in [lo,hi). */
    if (getenv("BB_HOOK_FILTER")) {
        static int freg; static long long foff; static uint64_t flo, fhi; static int fread_done;
        if (!fread_done) {
            char *e=(char *)getenv("BB_HOOK_FILTER");
            freg=(int)strtol(e,&e,0); foff=strtoll(e+1,&e,0); flo=strtoull(e+1,&e,0); fhi=strtoull(e+1,NULL,0);
            fread_done=1;
        }
        uint64_t base=freg<0 ? frame[0] : frame[-(1+freg)];
        uint64_t v=0; SIZE_T fgot;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(base+foff),&v,8,&fgot) || v<flo || v>=fhi) return;
    }
    /* BB_HOOK_FIXNAN=array_slot,count_slot (register slots as in BB_HOOK_FILTER): non-finite floats in the array
       become 1e19 (LBP3's sort keys: below the 1e20 of the padding, so a NaN key no longer sorts the padding's
       indices in front of real ones). Counted, the first few logged. */
    if (getenv("BB_HOOK_FIXNAN")) {
        char *e=(char *)getenv("BB_HOOK_FIXNAN");
        int ar=(int)strtol(e,&e,0), cr=(int)strtol(e+1,NULL,0);
        float *list=(float *)(uintptr_t)frame[-(1+ar)];
        uint32_t count=(uint32_t)frame[-(1+cr)];
        if (!list || count>1000000) return;
        static long fixed;
        for (uint32_t i=0;i<count;++i) {
            if (__builtin_isfinite(list[i])) continue;
            list[i]=1e19f;
            if (++fixed<=20 || fixed%1000==0) {
                char l[128]; int n=snprintf(l,sizeof(l),"FIXNAN #%ld: key %u of %u\n",fixed,i,count);
                DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),l,(DWORD)n,&w,NULL);
            }
        }
        return;
    }
    /* BB_HOOK_SET_WATCH=reg,offset,add (register slot as in BB_HOOK_FILTER; with BB_WATCH_ADDR=0): each hit points
       the hardware watchpoints at *(reg+offset)+add (a field of an object found at run time), and logs nothing else. */
    if (getenv("BB_HOOK_SET_WATCH")) {
        char *e=(char *)getenv("BB_HOOK_SET_WATCH");
        int wr=(int)strtol(e,&e,0); long long woff=strtoll(e+1,&e,0); long long wadd=strtoll(e+1,NULL,0);
        uint64_t q=0; SIZE_T wgot;
        uint64_t holder=(wr<0 ? frame[0] : frame[-(1+wr)])+woff;
        if (ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)holder,&q,8,&wgot) && q) {
            uint64_t want=(q+wadd)&~(uint64_t)7;
            if (want!=watch_address) {
                watch_address=want;
                char l[128]; int n=snprintf(l,sizeof(l),"SET_WATCH 0x%llx\n",(unsigned long long)want);
                DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),l,(DWORD)n,&w,NULL);
            }
        }
        return;
    }
    /* BB_HOOK_FLOATS=array_slot,count_slot[,count_offset] (register slots as in BB_HOOK_FILTER; count_slot -1: the
       u32 at guest rbp+count_offset): reports only hits whose float array has a NaN, an infinity or a value of 1e20
       or more (a sort key past the padding), with the first such entries. */
    if (getenv("BB_HOOK_FLOATS")) {
        char *e=(char *)getenv("BB_HOOK_FLOATS");
        int ar=(int)strtol(e,&e,0), cr=(int)strtol(e+1,&e,0);
        long long coff=*e==',' ? strtoll(e+1,NULL,0) : 0;
        const float *list=(const float *)(uintptr_t)frame[-(1+ar)];
        uint32_t count=cr==-1 ? *(const uint32_t *)(uintptr_t)(frame[0]+coff) : (uint32_t)frame[-(1+cr)];
        /* BB_HOOK_FLOATS_DEREF=off: the array is *(array_reg+off) and, with count_slot -2, the count is the u32 at
           array_reg+count_offset in bytes / 4 (a DMA list entry: size, then address). */
        if (getenv("BB_HOOK_FLOATS_DEREF")) {
            const uint64_t entry=frame[-(1+ar)];
            if (!entry) return;
            list=*(const float *const *)(uintptr_t)(entry+strtoll(getenv("BB_HOOK_FLOATS_DEREF"),NULL,0));
            if (cr==-2) count=*(const uint32_t *)(uintptr_t)(entry+coff)/4;
        }
        if (!list || count>1000000) return;
        char l[512]; int n=0, bad=0;
        for (uint32_t i=0; i<count; ++i) {
            const float v=list[i];
            /* FLT_MAX is the jobs' own padding: only NaN and infinities count (BB_HOOK_FLOATS_BIG=1: 1e20 and up too). */
            if (__builtin_isfinite(v) && (!getenv("BB_HOOK_FLOATS_BIG") || v<1e20f)) continue;
            if (!bad) n=snprintf(l,sizeof(l),"FLOATS 0x%llx: %u entries at %p, bad:",(unsigned long long)offset,count,(const void *)list);
            /* BB_HOOK_FLOATS_WATCH=1 (with BB_WATCH_ADDR=0): the first bad entry's address becomes the watched one. */
            if (!bad && getenv("BB_HOOK_FLOATS_WATCH") && !watch_address) watch_address=(uint64_t)(uintptr_t)&list[i]&~(uint64_t)7;
            if (++bad<=8) n+=snprintf(l+n,sizeof(l)-n," [%u]=%g(%08x)",i,v,*(const uint32_t *)&list[i]);
        }
        if (!bad) return;
        n+=snprintf(l+n,sizeof(l)-n," (%d bad)\n",bad);
        DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),l,(DWORD)n,&w,NULL);
        return;
    }
    /* BB_HOOK_UNIQUE=array_slot,count_slot (register slots as in BB_HOOK_FILTER): the array's length and its number
       of distinct entries, one line per hit. */
    if (getenv("BB_HOOK_UNIQUE")) {
        char *e=(char *)getenv("BB_HOOK_UNIQUE");
        int ar=(int)strtol(e,&e,0), cr=(int)strtol(e+1,NULL,0);
        const uint64_t *list=(const uint64_t *)(uintptr_t)frame[-(1+ar)];
        uint32_t count=(uint32_t)frame[-(1+cr)];
        if (!list || count>200000) return;
        uint64_t *copy=malloc(count*sizeof(uint64_t)+8);
        if (!copy) return;
        memcpy(copy,list,count*sizeof(uint64_t));
        for (uint32_t i=1; i<count; ++i) { uint64_t v=copy[i]; uint32_t j=i; while (j && copy[j-1]>v) { copy[j]=copy[j-1]; --j; } copy[j]=v; }
        uint32_t unique=count ? 1 : 0;
        for (uint32_t i=1; i<count; ++i) unique+=copy[i]!=copy[i-1];
        free(copy);
        char l[160]; struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
        int n=snprintf(l,sizeof(l),"UNIQUE [t=%lld] 0x%llx: %u entries, %u distinct\n",(long long)now.tv_sec,(unsigned long long)offset,count,unique);
        DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),l,(DWORD)n,&w,NULL);
        return;
    }
    /* BB_HOOK_ARRAY=array_reg:count_reg (saved-register names, e.g. rbx:r15): checks every entry of that
       pointer array and reports only calls with an entry outside guest memory, with the array's contents. */
    static int array_reg=-1, count_reg=-1;
    if (array_reg==-1) {
        static const char *names[]={"flags","rax","rcx","rdx","rsi","rdi","r8","r9","r10","r11","rbx","r12","r13","r14","r15"};
        const char *spec=getenv("BB_HOOK_ARRAY");
        array_reg=count_reg=-2;
        if (spec) for (int i=0; i<15; ++i) {
            size_t n=strlen(names[i]);
            if (!strncmp(spec,names[i],n) && spec[n]==':') array_reg=i+1;
            const char *colon=strchr(spec,':');
            if (colon && !strcmp(colon+1,names[i])) count_reg=i+1;
        }
    }
    if (array_reg>0 && count_reg>0) {
        const uint64_t *list=(const uint64_t *)(uintptr_t)frame[-array_reg];
        /* BB_HOOK_ARRAY_DEREF=offset: the array's address is stored at register+offset;
           BB_HOOK_ARRAY_INDEX=n (saved-register slot as in BB_HOOK_ARRAY's names: rax=1 ... r15=14): it starts at that index. */
        if (getenv("BB_HOOK_ARRAY_DEREF")) {
            uint64_t holder=frame[-array_reg]+strtoull(getenv("BB_HOOK_ARRAY_DEREF"),NULL,0);
            list=*(const uint64_t **)(uintptr_t)holder;
            if (getenv("BB_HOOK_ARRAY_INDEX")) list+=(uint32_t)frame[-(1+atoi(getenv("BB_HOOK_ARRAY_INDEX")))];
        }
        uint64_t count=frame[-count_reg]&0xffffffff, bad=UINT64_MAX;
        static volatile long checked;
        InterlockedIncrement(&checked);
        static __thread int dr_reported;
#ifdef _WIN32
        if (getenv("BB_WATCH_ADDR") && !dr_reported++) {
            CONTEXT dc={.ContextFlags=CONTEXT_DEBUG_REGISTERS};
            GetThreadContext(GetCurrentThread(),&dc);
            char l[160];
            int n=snprintf(l,sizeof(l),"DR check (thread %lu): Dr0=%llx Dr7=%llx\n",GetCurrentThreadId(),(unsigned long long)dc.Dr0,(unsigned long long)dc.Dr7);
            DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),l,(DWORD)n,&w,NULL);
        }
#else
        (void)dr_reported; /* the debug registers: Windows only */
#endif
        if (!list || count>4096) return;
        for (uint64_t i=0; i<count && bad==UINT64_MAX; ++i)
            if (list[i]<0x800000000ull || list[i]>=0xfc00000000ull) bad=i;
        if (bad==UINT64_MAX) return;
        { extern void runtime_memory_check_view(uintptr_t address); runtime_memory_check_view((uintptr_t)list); }
        char line[1024];
        int len=snprintf(line,sizeof(line),"ARRAY at 0x%llx (call %ld): %llu entries at %p, entry %llu = %llx (thread %lu):",
                         (unsigned long long)offset,checked,(unsigned long long)count,(void *)list,(unsigned long long)bad,
                         (unsigned long long)list[bad],GetCurrentThreadId());
        for (uint64_t i=0; i<count && i<48 && len<(int)sizeof(line)-20; ++i) len+=snprintf(line+len,sizeof(line)-len," %llx",(unsigned long long)list[i]);
        len+=snprintf(line+len,sizeof(line)-len,"\n");
        DWORD written;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)len,&written,NULL);
        return;
    }
    static volatile long count;
    long n=InterlockedIncrement(&count);
    static long max_lines=-1;
    if (max_lines<0) max_lines=getenv("BB_HOOK_MAX") ? strtol(getenv("BB_HOOK_MAX"),NULL,0) : 200;
    if (n>max_lines) return;
    char line[1024];
    int32_t va=0, vb=0;
    SIZE_T got;
    /* BB_HOOK_FIELD=offset: the int at that offset in the first argument instead of at its start. */
    static const char *field;
    if (!field) field=getenv("BB_HOOK_FIELD") ? getenv("BB_HOOK_FIELD") : "0";
    uint64_t at=a ? a+strtoull(field,NULL,0) : 0;
    int ra=at && ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)at,&va,4,&got) && got==4;
    int rb=b && ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)b,&vb,4,&got) && got==4;
    /* One write per event, the registers on the same line: lines of different threads cannot interleave. */
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    int len=snprintf(line,sizeof(line),"[t=%lld.%06ld] ",(long long)now.tv_sec,now.tv_nsec/1000);
    len+=snprintf(line+len,sizeof(line)-len,"HOOK #%ld 0x%llx(0x%llx [%s0x%x], 0x%llx [%s0x%x], 0x%llx) rax 0x%llx from guest 0x%llx (thread %lu)",
                     n,(unsigned long long)offset,(unsigned long long)a,ra?"":"?",(unsigned)va,(unsigned long long)b,
                     rb?"":"?",(unsigned)vb,(unsigned long long)c,(unsigned long long)rax,
                     (unsigned long long)(ret-(uintptr_t)image),GetCurrentThreadId());
    if (getenv("BB_HOOK_REGS"))
        len+=snprintf(line+len,sizeof(line)-len," | rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx r8=%llx r9=%llx r10=%llx r11=%llx r12=%llx r13=%llx r14=%llx r15=%llx",
                      (unsigned long long)frame[-11],(unsigned long long)frame[-3],(unsigned long long)frame[-4],
                      (unsigned long long)frame[-5],(unsigned long long)frame[-6],(unsigned long long)frame[-7],
                      (unsigned long long)frame[-8],(unsigned long long)frame[-9],(unsigned long long)frame[-10],
                      (unsigned long long)frame[-12],(unsigned long long)frame[-13],(unsigned long long)frame[-14],
                      (unsigned long long)frame[-15]);
    /* BB_HOOK_XMM=1: the low floats of xmm0-xmm3 at the site (saved by the stub below its registers). */
    if (getenv("BB_HOOK_XMM")) {
        const float *x=(const float *)((((uintptr_t)frame-120)&~(uintptr_t)15)-256);
        len+=snprintf(line+len,sizeof(line)-len," | xmm0-3 %.9g(%08x) %.9g(%08x) %.9g %.9g",(double)x[0],
                      *(const uint32_t *)&x[0],(double)x[4],*(const uint32_t *)&x[4],(double)x[8],(double)x[12]);
    }
    /* BB_HOOK_PEEK=reg,offset,index_reg,n (register slots as in BB_HOOK_FILTER): q=*(reg+offset); prints q+index*8
       and the n qwords there. */
    if (getenv("BB_HOOK_PEEK")) {
        char *e=(char *)getenv("BB_HOOK_PEEK");
        int preg=(int)strtol(e,&e,0); long long poff=strtoll(e+1,&e,0); int pidx=(int)strtol(e+1,&e,0); int pn=(int)strtol(e+1,NULL,0);
        uint64_t q=0; SIZE_T pgot;
        uint64_t holder=(preg<0 ? frame[0] : frame[-(1+preg)])+poff;
        /* BB_HOOK_PEEK_DIRECT=1: q is register+offset itself. */
        if (getenv("BB_HOOK_PEEK_DIRECT") || ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)holder,&q,8,&pgot)) {
            if (getenv("BB_HOOK_PEEK_DIRECT")) q=holder;
            uint64_t at=q+(pidx<0 ? 0 : 8*(uint64_t)(uint32_t)frame[-(1+pidx)]);
            len+=snprintf(line+len,sizeof(line)-len," | peek %llx->%llx:",(unsigned long long)holder,(unsigned long long)at);
            /* BB_HOOK_PEEK_DEREF=1: the qwords of the object the first entry points to instead. */
            if (getenv("BB_HOOK_PEEK_DEREF")) {
                uint64_t first=0;
                ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)at,&first,8,&pgot);
                len+=snprintf(line+len,sizeof(line)-len," *%llx:",(unsigned long long)first);
                at=first;
            }
            for (int i=0; i<pn && i<24 && len<(int)sizeof(line)-24; ++i) {
                uint64_t v=0;
                ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(at+8*i),&v,8,&pgot);
                len+=snprintf(line+len,sizeof(line)-len," %llx",(unsigned long long)v);
            }
        }
    }
    /* BB_HOOK_STACK=n: the first n stack slots at the hook site ([rsp] is a function's return address). */
    static long stack_slots=-1;
    if (stack_slots<0) stack_slots=getenv("BB_HOOK_STACK") ? strtol(getenv("BB_HOOK_STACK"),NULL,0) : 0;
    for (long s=0; s<stack_slots && s<12 && len<(int)sizeof(line)-24; ++s)
        len+=snprintf(line+len,sizeof(line)-len,"%s%llx",s ? " " : " | stack ",(unsigned long long)((uint64_t *)(uintptr_t)slot)[s]);
    len+=snprintf(line+len,sizeof(line)-len,"\n");
    DWORD written;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)len,&written,NULL);
    /* BB_HOOK_DUMP=bytes: a hex dump of the first argument's object, once. */
    static int dumped;
    const char *dump=getenv("BB_HOOK_DUMP");
    /* BB_HOOK_DUMP_ARG=3: dump the third argument's object instead. */
    uint64_t dump_at=getenv("BB_HOOK_DUMP_ADDR") ? strtoull(getenv("BB_HOOK_DUMP_ADDR"),NULL,0) :
                     getenv("BB_HOOK_DUMP_ARG") && atoi(getenv("BB_HOOK_DUMP_ARG"))==3 ? c : a;
    if (dump && !dumped && dump_at) {
        dumped=1;
        size_t bytes=strtoul(dump,NULL,0);
        for (size_t at=0; at<bytes; at+=32) {
            uint64_t row[4]={0};
            if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(dump_at+at),row,sizeof(row),&got)) break;
            len=snprintf(line,sizeof(line),"  +%04zx: %016llx %016llx %016llx %016llx\n",at,(unsigned long long)row[0],
                         (unsigned long long)row[1],(unsigned long long)row[2],(unsigned long long)row[3]);
            WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)len,&written,NULL);
        }
    }
    /* With BB_HOOK_RANGE: the 16 bytes before and after the third argument (an allocator's header). */
    uint64_t around[4];
    if (range_hi && c>=16 && ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(c-16),around,sizeof(around),&got) &&
        got==sizeof(around)) {
        len=snprintf(line,sizeof(line),"  around 0x%llx: %016llx %016llx | %016llx %016llx\n",(unsigned long long)c,
                     (unsigned long long)around[0],(unsigned long long)around[1],(unsigned long long)around[2],
                     (unsigned long long)around[3]);
        WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)len,&written,NULL);
    }
}
/* lbppc: LBPPC_RENDER_RES=WxH: LBP3 renders at that size instead of 1920x1080. Its video setup (0x5bed0) stores
 * the display size and pitch, and its render target setup (0x424790, 0x426dc0, 0x427940) creates every
 * screen-sized target with immediate sizes: full, double height, 2/3, 1/3, 1/4 and 1/6 of 1920x1080. Each is
 * scaled to the requested size (CUSA00473 1.28; checked against the original bytes, else nothing changes). */
static unsigned char *near_image_alloc(void);
void lbp3_page_shade_install(unsigned char *image, unsigned char *page); /* runtime_lbp3_page_shade.c */
static void render_res_install(void) {
    const char *spec=getenv("LBPPC_RENDER_RES");
    if (!spec || !*spec) return;
    unsigned w=0, h=0;
    if (sscanf(spec,"%ux%u",&w,&h)!=2 || w<640 || h<360 || w>7680 || h>4320) {
        fprintf(stderr,"LBPPC_RENDER_RES: '%s' is not WxH\n",spec); return;
    }
    /* 5120 wide stops the game (a corrupted shader or a fault while loading, every time); 4480 works. */
    if (w>4480) { fprintf(stderr,"LBPPC_RENDER_RES: %ux%u is wider than 4480, which LBP3 does not survive yet\n",w,h); return; }
    /* lbppc (0.2.0, M-R13): LBPPC_OUTPUT_RES=WxH, larger than the render size, same aspect: the display buffers (and
       the UI the game draws into them) at that size, the scene at LBPPC_RENDER_RES; a temporal upscaler fills them
       (LittleBigPlanet 3 PC's "Output Resolution" template, their F108 super resolution). */
    unsigned ow=w, oh=h;
    if (getenv("LBPPC_OUTPUT_RES") && *getenv("LBPPC_OUTPUT_RES")) {
        unsigned x=0, y=0;
        if (sscanf(getenv("LBPPC_OUTPUT_RES"),"%ux%u",&x,&y)!=2 || x<w || y<h || x>4480 || y>4320 ||
            fabs((double)x/y-(double)w/h)>0.01*(double)w/h)
            fprintf(stderr,"LBPPC_OUTPUT_RES: '%s' is not a size above %ux%u with its aspect: the display stays at the render size\n",
                    getenv("LBPPC_OUTPUT_RES"),w,h);
        else { ow=x; oh=y; }
    }
    static const struct { uint32_t w_at, h_at; uint16_t w, h; } targets[]={
    {0x424bf6,0x424bfb,1920,1080}, {0x424c46,0x424c4b,1920,1080}, {0x4270ad,0x4270b2,1920,1080},
    {0x42711a,0x42711f,1920,1080}, {0x427a14,0x427a19,1920,1080}, {0x427a3f,0x427a44,1920,1080},
    {0x427a67,0x427a6c,480,270}, {0x427a8f,0x427a94,480,270}, {0x427b83,0x427b88,1920,1080},
    {0x427bab,0x427bb0,1920,1080}, {0x427bd3,0x427bd8,1920,1080}, {0x427bfe,0x427c03,1920,1080},
    {0x427c29,0x427c2e,1920,1080}, {0x427c51,0x427c56,1920,1080}, {0x427c79,0x427c7e,1920,1080},
    {0x427ca1,0x427ca6,1920,1080}, {0x427d1d,0x427d22,1280,720}, {0x427d3e,0x427d43,640,360},
    {0x427d62,0x427d67,320,180}, {0x427d8d,0x427d92,1920,1080}, {0x427db5,0x427dba,1920,1080},
    {0x427e91,0x427e96,1920,1080}, {0x427ebc,0x427ec1,1920,1080}, {0x427ef1,0x427ef6,1920,2160},
    {0x427f19,0x427f1e,1920,1080}, {0x427f4b,0x427f50,1920,2160}, {0x427f73,0x427f78,1920,1080},
    {0x427fce,0x427fd3,1920,1080}, {0x427ff6,0x427ffb,1920,1080}, {0x42809f,0x4280a4,1920,1080}
    };
    static const struct { uint32_t at, value; } display[]={{0x5bf85,0x780},{0x5bf93,0x438},{0x5bfa0,0x1e00}};
    /* The same setup also describes some of those targets as textures, to read them back (the screen copies the pod
       computer and pause menu fade from): 16-bit width and height, a 32-bit row pitch (1920*4) and one 32-bit
       height. Left at 1080p, they show a zoomed corner of the screen (a grey wash with a giant Sackboy). */
    static const struct { uint32_t at; uint16_t value; } texture16[]={
    {0x424c94,1920}, {0x424c9a,1080}, {0x424ce0,1920}, {0x424ce9,1080},
    {0x42704d,1920}, {0x427053,1080}, {0x4271ba,1920}, {0x4271c3,1080}
    };
    static const struct { uint32_t at, value; } texture32[]={{0x424c8c,0x1e00},{0x4271cb,0x1e00},{0x424bf1,0x438}};
    for (size_t i=0;i<sizeof(display)/sizeof(*display);++i) {
        uint32_t v; memcpy(&v,image+display[i].at,4);
        if (v!=display[i].value) { fprintf(stderr,"LBPPC_RENDER_RES: unexpected game code, not applied\n"); return; }
    }
    for (size_t i=0;i<sizeof(targets)/sizeof(*targets);++i) {
        uint32_t a, b; memcpy(&a,image+targets[i].w_at,4); memcpy(&b,image+targets[i].h_at,4);
        if (a!=targets[i].w || b!=targets[i].h) { fprintf(stderr,"LBPPC_RENDER_RES: unexpected game code, not applied\n"); return; }
    }
    for (size_t i=0;i<sizeof(texture16)/sizeof(*texture16);++i) {
        uint16_t v; memcpy(&v,image+texture16[i].at,2);
        if (v!=texture16[i].value) { fprintf(stderr,"LBPPC_RENDER_RES: unexpected game code, not applied\n"); return; }
    }
    for (size_t i=0;i<sizeof(texture32)/sizeof(*texture32);++i) {
        uint32_t v; memcpy(&v,image+texture32[i].at,4);
        if (v!=texture32[i].value) { fprintf(stderr,"LBPPC_RENDER_RES: unexpected game code, not applied\n"); return; }
    }
    /* The render targets of the second memory type come out of a region of fixed size (0x2441400 bytes, set at
       0x1517d): past it the game stops with a fatal error (0xa0020006). It grows with the pixel count. */
    uint32_t region; memcpy(&region,image+0x15180,4);
    if (region!=0x2441400) { fprintf(stderr,"LBPPC_RENDER_RES: unexpected game code, not applied\n"); return; }
    const double area=(double)w*h/(1920.0*1080.0);
    const uint64_t grown=((uint64_t)(0x2441400*(area>1.0 ? area : 1.0))+0xfffff)&~(uint64_t)0xfffff;
    if (grown>0xffffffffull) { fprintf(stderr,"LBPPC_RENDER_RES: %ux%u is too large\n",w,h); return; }
    /* The camera's constructor (0x3fdba0) stores its aspect, 16:9, beside its 60 degree vertical field of view: with the
       size's aspect the view widens (ultrawide) instead of stretching. The menus and HUD lay themselves out by it. */
    uint32_t aspect_bits; memcpy(&aspect_bits,image+0x3fdbc3,4);
    if (aspect_bits!=0x3fe38e39) { fprintf(stderr,"LBPPC_RENDER_RES: unexpected game code, not applied\n"); return; }
    const float aspect=(float)w/(float)h;
    /* Online the game also steps by the camera's aspect (who is on screen, pulling in a player left behind), and players'
       worlds must step alike ("The game diverged" when one was ultrawide). There the camera keeps 16:9 and only its
       projection (0x3fe160, which reads the aspect at 0x3fe17f) gets the screen's, from a stub that also redoes the
       comparison after the read. LBPPC_ASPECT_SPLIT=1/0 forces it on or off (tests). */
    const char *split_env=getenv("LBPPC_ASPECT_SPLIT"), *npid=getenv("BB_SHADNET_NPID");
    const int split=split_env ? split_env[0]=='1' : npid && *npid;
    static const unsigned char aspect_read[]={0xc5,0xfa,0x10,0x53,0x08, 0xc5,0xf8,0x2e,0xd1}; /* vmovss xmm2,[rbx+8]; vucomiss xmm2,xmm1 */
    unsigned char *stub=NULL;
    if (split && aspect>16.0f/9.0f+0.01f) {
        if (memcmp(image+0x3fe17f,aspect_read,sizeof(aspect_read))) fputs("LBPPC_RENDER_RES: unexpected camera code, the view stays 16:9 online\n",stderr);
        else if (!(stub=near_image_alloc())) fputs("LBPPC_RENDER_RES: no memory near the image, the view stays 16:9 online\n",stderr);
    }
    if (stub) {
        /* stub: vmovss xmm2,[rip+aspect]; vucomiss xmm2,xmm1; ret. Called in place of the read; ret leaves the flags.
           While the game renders a picture of its own (0x132d698, set by 0x4020f0 only: a saved Pod or costume's icon),
           the camera's own 16:9 stays, see LBPPC_PICTURE_FIX below. */
        unsigned char *o=stub;
        float *wide=(float *)(stub+32);
        *wide=aspect;
        const char *keep=getenv("LBPPC_PICTURE_FIX");
        if (!(keep && keep[0]=='0')) {
            *o++=0x80; *o++=0x3d; { int32_t d=(int32_t)((intptr_t)(image+0x132d698)-(intptr_t)(o+5)); memcpy(o,&d,4); o+=4; }
            *o++=0x00;                          /* cmp byte [rip+rendering a picture],0 */
            memcpy(o,aspect_read,5); o+=5;      /* vmovss xmm2,[rbx+8] */
            *o++=0x75; *o++=0x08;               /* jne past the wide aspect */
        }
        *o++=0xc5; *o++=0xfa; *o++=0x10; *o++=0x15; { int32_t d=(int32_t)((unsigned char *)wide-(o+4)); memcpy(o,&d,4); o+=4; }
        memcpy(o,aspect_read+5,4); o+=4;
        *o++=0xc3;
        const int32_t rel=(int32_t)((intptr_t)stub-(intptr_t)(image+0x3fe17f+5));
        image[0x3fe17f]=0xe8; memcpy(image+0x3fe180,&rel,4);
        static const unsigned char nop4[]={0x0f,0x1f,0x40,0x00};
        memcpy(image+0x3fe184,nop4,4);
        printf("Runtime: online, the game steps with a 16:9 camera and the view is drawn at %.3f\n",aspect);
        /* The Popit's size (0x3fe990, called only by the Popit's matrix 0x6f4d80) divides by the projection's x scale
           times the camera's aspect, which is 1/tan(fov/2) when both come from one aspect. Here the projection is wide
           and the aspect 16:9, so the Popit came out as much too big as the screen is wider than 16:9 (2x at 32:9).
           It now takes the projection's y scale (+0xf4), the same 1/tan(fov/2). LBPPC_POPIT_SIZE_FIX=0 turns it off. */
        static const unsigned char size_read[]={0xc5,0xfa,0x10,0x8f,0xe0,0x00,0x00,0x00, 0xc5,0xf2,0x59,0x4f,0x08}; /* vmovss xmm1,[rdi+0xe0]; vmulss xmm1,xmm1,[rdi+8] */
        const char *popit_fix=getenv("LBPPC_POPIT_SIZE_FIX");
        if (popit_fix && popit_fix[0]=='0') {}
        else if (memcmp(image+0x3fe9c2,size_read,sizeof(size_read))) fputs("LBPPC_RENDER_RES: unexpected Popit code, its size stays as it was online\n",stderr);
        else {
            static const unsigned char y_scale[]={0xc5,0xfa,0x10,0x8f,0xf4,0x00,0x00,0x00, 0x0f,0x1f,0x44,0x00,0x00}; /* vmovss xmm1,[rdi+0xf4]; nop5 */
            memcpy(image+0x3fe9c2,y_scale,sizeof(y_scale));
        }
        /* The same sum for a flat thing that keeps its size on the screen wherever it is in the world (0x3fe9f0, called only
           by the card with a level's name over its badge, 0x944cb0): signed in, that card was as much too big, and hung over
           its badge in the wrong place, while "Play" and "More!" behind it were right. LBPPC_LEVEL_CARD_FIX=0 turns it off. */
        static const unsigned char card_read[]={0xc5,0xfa,0x10,0xb6,0xe0,0x00,0x00,0x00, 0xc5,0xca,0x59,0x76,0x08}; /* vmovss xmm6,[rsi+0xe0]; vmulss xmm6,xmm6,[rsi+8] */
        const char *card_fix=getenv("LBPPC_LEVEL_CARD_FIX");
        if ((card_fix && card_fix[0]=='0') || aspect<16.0f/9.0f+0.01f) {}
        else if (memcmp(image+0x3fea32,card_read,sizeof(card_read))) fputs("LBPPC_RENDER_RES: unexpected level card code, its size stays as it was online\n",stderr);
        else {
            static const unsigned char y_scale[]={0xc5,0xfa,0x10,0xb6,0xf4,0x00,0x00,0x00, 0x0f,0x1f,0x44,0x00,0x00}; /* vmovss xmm6,[rsi+0xf4]; nop5 */
            memcpy(image+0x3fea32,y_scale,sizeof(y_scale));
        }
    } else {
        memcpy(image+0x3fdbc3,&aspect,4);
    }
    if (fabsf(aspect-16.0f/9.0f)>0.01f) lbp3_page_shade_install(image,near_image_alloc());
    /* The 2D layer's canvas (menus, button prompts, subtitles), 1280x720 at 0x1060a04/0x1060a08: its projection
       (0x40ff8b) and the layout read it, so at the screen's aspect the layer widens instead of stretching. */
    /* LBPPC_UI_STRETCH=1 keeps the stretched layer. */
    const char *stretch=getenv("LBPPC_UI_STRETCH");
    if (aspect>16.0f/9.0f+0.01f && !(stretch && stretch[0]=='1')) {
        int32_t canvas[2]; memcpy(canvas,image+0x1060a04,8);
        if (canvas[0]!=1280 || canvas[1]!=720) fprintf(stderr,"2D canvas: unexpected game data, not widened\n");
        else {
            canvas[0]=(int32_t)lroundf(720.0f*aspect);
            memcpy(image+0x1060a04,canvas,4);
            printf("Runtime: 2D canvas widened to %dx%d\n",canvas[0],canvas[1]);
            /* Some of the layout doesn't read the canvas but has the 1280-wide screen's centre (640) or right edge
               built in: the loading screen's text, button prompts. They move to the wide canvas's.
               LBPPC_UI_CENTRE_FIX=0 leaves them (diagnostics). */
            const char *fix=getenv("LBPPC_UI_CENTRE_FIX");
            static const struct { uint32_t at; float value; } fixed[]={
                {0xe675c0,640.0f},  /* the screen's centre, returned by 0x27eca0 */
                {0xe8f668,640.0f},  /* a 1200-wide text box's centre (0x50879d) */
                {0xe90394,640.0f},  /* 0x513298 and three more */
                {0xe903b8,1280.0f}, /* 0x513831 */
                {0xe90448,640.0f},  /* 0x5192c1 */
                {0xe9046c,640.0f},  /* 0x5197a1 */
            };
            int ok=1;
            for (size_t i=0;i<sizeof(fixed)/sizeof(*fixed);++i) if (memcmp(image+fixed[i].at,&fixed[i].value,4)) ok=0;
            if (!ok) fprintf(stderr,"2D canvas: unexpected game data, centred layout not moved\n");
            else if (!(fix && fix[0]=='0')) {
                const float wide=(float)canvas[0];
                for (size_t i=0;i<sizeof(fixed)/sizeof(*fixed);++i) {
                    const float v=fixed[i].value*wide/1280.0f;
                    memcpy(image+fixed[i].at,&v,4);
                }
            }
            /* lbppc: the loading screen's hint text is drawn with a 1280x720 screen built in (0x514022), so on the
               wide canvas it came out stretched and to the left. It gets the canvas's width, as 0x53e1c9 does. The
               text is shrunk to 0.4 around that screen's middle and moved by 60 minus the dashed line's left end
               (0x513f44), which only lines up at 1280 wide; the 60 grows by the extra width so the text starts under
               the line again. LBPPC_LOADING_TEXT_FIX=0 leaves it. */
            const char *hint=getenv("LBPPC_LOADING_TEXT_FIX");
            static const unsigned char hint_size[]={0xbe,0x00,0x05,0x00,0x00,0xba,0xd0,0x02,0x00,0x00};
            static const unsigned char hint_move[]={0xc5,0xfa,0x10,0x05,0x44,0xc4,0x97,0x00,0xc5,0xfa,0x5c,0x85};
            if (memcmp(image+0x514022,hint_size,sizeof(hint_size)) || memcmp(image+0x513f44,hint_move,sizeof(hint_move)))
                fprintf(stderr,"2D canvas: unexpected game data, loading screen text not widened\n");
            else if (!(hint && hint[0]=='0')) {
                float *shift=(float *)near_image_alloc();
                if (shift) {
                    *shift=60.0f+(float)(canvas[0]-1280);
                    const int32_t d=(int32_t)((intptr_t)shift-(intptr_t)(image+0x513f4c));
                    memcpy(image+0x513f48,&d,4);
                    memcpy(image+0x514023,&canvas[0],4);
                }
            }
            /* Photos (#14, ultrawide): the photo code sizes its pictures as a half or a quarter of the canvas
               (0x4026ff, 0x402ea8: the photo; 0x4045dc, 0x4046e1: a copy and texture made from it) and cuts them,
               centred, from the 640x360 and 320x180 targets, which keep their 16:9 size. With the wide canvas the
               picture was wider than the target (853 at 2560x1080): the centring offset went negative and the copy
               read past it (a crash in 0x4014f0). Those four reads take the 1280-wide canvas they were made for:
               lea reg,[rip+canvas width]; mov reg,[reg] -> mov reg,1280; nop. */
            static const struct { uint32_t at; unsigned char reg_lea, reg_mov, mov_imm; } photo[]={
                {0x4026ff,0x0d,0x09,0xb9}, /* rcx */
                {0x402ea8,0x05,0x00,0xb8}, /* rax */
                {0x4045dc,0x05,0x00,0xb8},
                {0x4046e1,0x05,0x00,0xb8},
            };
            int photo_ok=1;
            for (size_t i=0;i<sizeof(photo)/sizeof(*photo)&&photo_ok;++i) {
                const unsigned char *p=image+photo[i].at; int32_t disp; memcpy(&disp,p+3,4);
                photo_ok=p[0]==0x48 && p[1]==0x8d && p[2]==photo[i].reg_lea && p[7]==0x8b && p[8]==photo[i].reg_mov &&
                         photo[i].at+7+(int64_t)disp==0x1060a04;
            }
            if (!photo_ok) fprintf(stderr,"2D canvas: unexpected photo code, photos may crash on a wide screen\n");
            else for (size_t i=0;i<sizeof(photo)/sizeof(*photo);++i) {
                unsigned char *p=image+photo[i].at;
                const unsigned char code[9]={photo[i].mov_imm,0x00,0x05,0x00,0x00,0x0f,0x1f,0x40,0x00};
                memcpy(p,code,sizeof(code));
            }
        }
    }
    /* lbppc: Take A Photo on a screen wider than 16:9. The photo camera (0x782880) is a copy of the view's camera,
       projection included, cut down to the frame around the photo point; the frame is the same part of each axis
       (0x1c0 of the photo object). With the wide projection the frame was as wide as the screen's shape and the
       picture, 16:9, came out squeezed. Now the copy's projection (its x row, at 0x20 and 0xe0) is narrowed to 16:9,
       and the frame's width by the same factor where the frame, its countdown and the frame size getters read it
       (0x782486, 0x780922, 0x78272d, 0x7800e0, 0x780130): the frame on screen is 16:9 and the picture is what it shows.
       LBPPC_PHOTO_FIX=0 leaves photos as they were. */
    const char *photo_fix=getenv("LBPPC_PHOTO_FIX");
    if (aspect>16.0f/9.0f+0.01f && !(photo_fix && photo_fix[0]=='0')) {
        static const unsigned char cam_copy_end[]={0x49,0x8b,0x7e,0x18, 0x48,0x8b,0x07}; /* mov rdi,[r14+0x18]; mov rax,[rdi] */
        static const unsigned char size_get[]={0xc5,0xf8,0x28,0x87,0xc0,0x01,0x00,0x00, 0xc3}; /* vmovaps xmm0,[rdi+0x1c0]; ret */
        static const unsigned char half_store[]={0xc4,0xc1,0x78,0x29,0x06}; /* vmovaps [r14],xmm0 */
        static const unsigned char label_add[]={0xc5,0xf8,0x58,0x83,0xc0,0x01,0x00,0x00}; /* vaddps xmm0,xmm0,[rbx+0x1c0] */
        static const unsigned char size_load[]={0xc5,0xf8,0x28,0x83,0xc0,0x01,0x00,0x00}; /* vmovaps xmm0,[rbx+0x1c0] */
        static const unsigned char frame_load[]={0xc5,0xf8,0x28,0x93,0xc0,0x01,0x00,0x00}; /* vmovaps xmm2,[rbx+0x1c0] */
        unsigned char *ps=NULL;
        if (memcmp(image+0x782a07,cam_copy_end,sizeof(cam_copy_end)) || memcmp(image+0x7800e0,size_get,sizeof(size_get)) ||
            memcmp(image+0x78019d,half_store,sizeof(half_store)) || memcmp(image+0x78272d,label_add,sizeof(label_add)) ||
            memcmp(image+0x780922,size_load,sizeof(size_load)) ||
            memcmp(image+0x782486,frame_load,sizeof(frame_load)))
            fputs("Photos: unexpected game code, photos stay squeezed on a wide screen\n",stderr);
        else ps=near_image_alloc();
        if (ps) {
            float *wide_by=(float *)(ps+0x200), *sixteen_nine=wide_by+1;
            *wide_by=aspect/(16.0f/9.0f); *sixteen_nine=16.0f/9.0f;
            unsigned char *o=ps;
#define PHOTO_RIP(op,slot) do { memcpy(o,op,4); o+=4; int32_t d=(int32_t)((unsigned char *)(slot)-(o+4)); memcpy(o,&d,4); o+=4; } while (0)
            /* At the end of the copy (rbx): the x row of its projection (0xe0) and of projection times view (0x20)
               times the factor, its aspect 16:9; then the moved instructions. */
            unsigned char *narrow=o;
            PHOTO_RIP("\xc5\xfa\x10\x05",wide_by);                       /* vmovss xmm0,[factor] */
            static const uint32_t column[]={0x20,0x30,0x40,0x50,0xe0,0xf0,0x100,0x110};
            for (size_t i=0;i<sizeof(column)/sizeof(*column);++i) {
                memcpy(o,"\xc5\xfa\x59\x8b",4); memcpy(o+4,&column[i],4); o+=8; /* vmulss xmm1,xmm0,[rbx+column] */
                memcpy(o,"\xc5\xfa\x11\x8b",4); memcpy(o+4,&column[i],4); o+=8; /* vmovss [rbx+column],xmm1 */
            }
            PHOTO_RIP("\xc5\xfa\x10\x0d",sixteen_nine);                  /* vmovss xmm1,[16/9] */
            memcpy(o,"\xc5\xfa\x11\x4b\x08",5); o+=5;                    /* vmovss [rbx+8],xmm1 */
            memcpy(o,cam_copy_end,sizeof(cam_copy_end)); o+=sizeof(cam_copy_end);
            *o++=0xc3;
            /* The frame size getter: x divided by the factor. */
            unsigned char *get=o;
            memcpy(o,size_get,8); o+=8;
            PHOTO_RIP("\xc5\xfa\x5e\x05",wide_by);                       /* vdivss xmm0,xmm0,[factor] */
            *o++=0xc3;
            /* The frame's half size (0x780130), before it is stored. */
            unsigned char *half=o;
            PHOTO_RIP("\xc5\xfa\x5e\x05",wide_by);
            memcpy(o,half_store,sizeof(half_store)); o+=sizeof(half_store);
            *o++=0xc3;
            /* The frame as it is drawn (0x782450): its width (the first float; the height is the second). */
            unsigned char *frame=o;
            memcpy(o,frame_load,sizeof(frame_load)); o+=sizeof(frame_load);
            PHOTO_RIP("\xc5\xea\x5e\x15",wide_by);                       /* vdivss xmm2,xmm2,[factor] */
            *o++=0xc3;
            /* The frame's box as it grows in from the photo point (0x780922). */
            unsigned char *box=o;
            memcpy(o,size_load,sizeof(size_load)); o+=sizeof(size_load);
            PHOTO_RIP("\xc5\xfa\x5e\x05",wide_by);
            *o++=0xc3;
            /* The countdown, drawn at the frame's corner. */
            unsigned char *label=o;
            memcpy(o,"\xc5\xf8\x28\x8b\xc0\x01\x00\x00",8); o+=8;        /* vmovaps xmm1,[rbx+0x1c0] */
            PHOTO_RIP("\xc5\xf2\x5e\x0d",wide_by);                       /* vdivss xmm1,xmm1,[factor] */
            memcpy(o,"\xc5\xf8\x58\xc1",4); o+=4;                        /* vaddps xmm0,xmm0,xmm1 */
            *o++=0xc3;
#undef PHOTO_RIP
            static const struct { uint32_t at, length; unsigned char op; } site[]={
                {0x782a07,7,0xe8},{0x7800e0,9,0xe9},{0x78019d,5,0xe8},{0x78272d,8,0xe8},{0x780922,8,0xe8},{0x782486,8,0xe8}};
            unsigned char *const to[]={narrow,get,half,label,box,frame};
            for (size_t i=0;i<sizeof(site)/sizeof(*site);++i) {
                unsigned char *p=image+site[i].at;
                const int32_t rel=(int32_t)((intptr_t)to[i]-(intptr_t)(p+5));
                p[0]=site[i].op; memcpy(p+1,&rel,4);
                memset(p+5,0x90,site[i].length-5);
            }
            printf("Runtime: photos framed and taken at 16:9 on the wide screen\n");
        }
    }
    /* lbppc: Pictures the game takes itself (the Pod when its decoration is saved, icons of objects and costumes,
       captures from scripts) on a screen wider than 16:9. Each is a render of the scene with its own copy of a camera
       (0x4020f0, the only place), kept as a 16:9 picture or the square in its middle. A camera with the wide
       projection put the whole width into it, squeezed. The copy's x column (of view times projection at 0x20 and of
       the projection at 0xe0) is narrowed to 16:9, and the x row of the inverse (0x120) goes back by the same factor,
       before the copy's planes are worked out (0x3fded0). Cameras that aren't wide, such as Take A Photo's above, are
       left alone. LBPPC_PICTURE_FIX=0 leaves these pictures as they were. */
    const char *picture_fix=getenv("LBPPC_PICTURE_FIX");
    if (aspect>16.0f/9.0f+0.01f && !(picture_fix && picture_fix[0]=='0')) {
        static const unsigned char planes_call[]={0xbe,0x01,0x00,0x00,0x00, 0x48,0x89,0xdf, 0xe8,0x6b,0xbd,0xff,0xff}; /* mov esi,1; mov rdi,rbx; call 0x3fded0 */
        unsigned char *ps=NULL;
        if (memcmp(image+0x402158,planes_call,sizeof(planes_call)))
            fputs("Pictures: unexpected game code, saved pictures stay squeezed on a wide screen\n",stderr);
        else ps=near_image_alloc();
        if (ps) {
            float *number=(float *)(ps+0x200); /* factor, 1/factor, 16:9, and the aspect from which a camera is wide */
            number[0]=aspect/(16.0f/9.0f); number[1]=1.0f/number[0]; number[2]=16.0f/9.0f;
            number[3]=(aspect+16.0f/9.0f)*0.5f;
            unsigned char *o=ps;
#define PICTURE_RIP(op,slot) do { memcpy(o,op,4); o+=4; int32_t d=(int32_t)((unsigned char *)(slot)-(o+4)); memcpy(o,&d,4); o+=4; } while (0)
            memcpy(o,"\xc5\xfa\x10\x87\xf4\x00\x00\x00",8); o+=8;  /* vmovss xmm0,[rdi+0xf4] */
            memcpy(o,"\xc5\xfa\x5e\x87\xe0\x00\x00\x00",8); o+=8;  /* vdivss xmm0,xmm0,[rdi+0xe0]: the projection's aspect */
            PICTURE_RIP("\xc5\xf8\x2e\x05",number+3);                /* vucomiss xmm0,[wide from] */
            *o++=0x0f; *o++=0x82; unsigned char *skip=o; o+=4;        /* jb done (also when not a number) */
            PICTURE_RIP("\xc5\xfa\x10\x05",number);                  /* vmovss xmm0,[factor] */
            static const uint32_t column[]={0x20,0x30,0x40,0x50,0xe0,0xf0,0x100,0x110};
            for (size_t i=0;i<sizeof(column)/sizeof(*column);++i) {
                memcpy(o,"\xc5\xfa\x59\x8f",4); memcpy(o+4,&column[i],4); o+=8; /* vmulss xmm1,xmm0,[rdi+column] */
                memcpy(o,"\xc5\xfa\x11\x8f",4); memcpy(o+4,&column[i],4); o+=8; /* vmovss [rdi+column],xmm1 */
            }
            PICTURE_RIP("\xc5\xfa\x10\x05",number+1);                /* vmovss xmm0,[1/factor] */
            memcpy(o,"\xc5\xf8\xc6\xc0\x00",5); o+=5;              /* vshufps xmm0,xmm0,xmm0,0 */
            memcpy(o,"\xc5\xf8\x59\x8f\x20\x01\x00\x00",8); o+=8;  /* vmulps xmm1,xmm0,[rdi+0x120] */
            memcpy(o,"\xc5\xf8\x11\x8f\x20\x01\x00\x00",8); o+=8;  /* vmovups [rdi+0x120],xmm1 */
            PICTURE_RIP("\xc5\xfa\x10\x05",number+2);                /* vmovss xmm0,[16/9] */
            memcpy(o,"\xc5\xfa\x11\x47\x08",5); o+=5;              /* vmovss [rdi+8],xmm0 */
#undef PICTURE_RIP
            int32_t d=(int32_t)(o-(skip+4)); memcpy(skip,&d,4);
            *o++=0xe9; d=(int32_t)((intptr_t)(image+0x3fded0)-(intptr_t)(o+4)); memcpy(o,&d,4);
            d=(int32_t)((intptr_t)ps-(intptr_t)(image+0x402165)); memcpy(image+0x402161,&d,4);
            printf("Runtime: pictures the game takes itself are 16:9 on the wide screen\n");
        }
    }
    /* lbppc: the Community screen's categories (scripts/community_wide.py shows more of them side by side on a wide
       screen). The game asks the server for them 5 at a time, one request at a time (0x554a60, which works out the
       page of the category it needs), so the added cards waited for two or three more pages in a row, about 2 s each,
       the first time the screen was opened. Here a page is 20 categories (the server's lists have about 17), asked
       for in one request: no more requests than before, usually fewer. The game sends the page size as
       num_categories_with_results too, so each category still comes with its level, and the reply is stored by its
       start and length (0x557cf0) whatever its size. Only with the wider Community screen; LBPPC_COMMUNITY_PAGE=5
       keeps the game's pages (another number from 5 to 50 sets the page size). */
    const char *cards_env=getenv("LBPPC_COMMUNITY_CARDS"), *page_env=getenv("LBPPC_COMMUNITY_PAGE");
    const int page=page_env && *page_env ? atoi(page_env) : 20;
    if (aspect>16.0f/9.0f+0.01f && !(cards_env && cards_env[0]=='0') && page>5 && page<=50) {
        static const unsigned char paging[]={0x44,0x89,0xf9, 0xba,0xcd,0xcc,0xcc,0xcc, 0x48,0x0f,0xaf,0xd1, 0x48,0xc1,0xea,0x22,
            0x8d,0x34,0x92, 0x89,0xc2, 0x29,0xf2, 0x85,0xc0, 0x0f,0x95,0xc0, 0x83,0xfa,0x05, 0x0f,0x9c,0xc1, 0x84,0xc1,
            0xb9,0x05,0x00,0x00,0x00, 0x0f,0x45,0xca}; /* first = index/5*5; count = 5, or what is left of a known list */
        unsigned char *pg=NULL;
        if (memcmp(image+0x554b36,paging,sizeof(paging)))
            fputs("Community: unexpected game code, its categories come 5 at a time\n",stderr);
        else pg=near_image_alloc();
        if (pg) {
            unsigned char *o=pg;
            const uint32_t n=(uint32_t)page;
            *o++=0x50;                                         /* push rax (the list's length) */
            *o++=0x44; *o++=0x89; *o++=0xf8;                   /* mov eax,r15d (the category) */
            *o++=0x31; *o++=0xd2;                              /* xor edx,edx */
            *o++=0xb9; memcpy(o,&n,4); o+=4;                   /* mov ecx,page */
            *o++=0xf7; *o++=0xf1;                              /* div ecx */
            *o++=0x69; *o++=0xf0; memcpy(o,&n,4); o+=4;        /* imul esi,eax,page: the page's first */
            *o++=0x58;                                         /* pop rax */
            *o++=0x89; *o++=0xc2; *o++=0x29; *o++=0xf2;        /* mov edx,eax; sub edx,esi: what is left */
            *o++=0xb9; memcpy(o,&n,4); o+=4;                   /* mov ecx,page */
            *o++=0x85; *o++=0xc0; *o++=0x74; *o++=0x06;        /* test eax,eax; je back (length not known yet) */
            *o++=0x39; *o++=0xca; *o++=0x7d; *o++=0x02;        /* cmp edx,ecx; jge back */
            *o++=0x89; *o++=0xd1;                              /* mov ecx,edx: the last, shorter page */
            *o++=0xe9; { int32_t d=(int32_t)((intptr_t)(image+0x554b62)-(intptr_t)(o+4)); memcpy(o,&d,4); }
            memset(image+0x554b36,0x90,sizeof(paging));
            image[0x554b36]=0xe9; { int32_t d=(int32_t)((intptr_t)pg-(intptr_t)(image+0x554b3b)); memcpy(image+0x554b37,&d,4); }
            printf("Runtime: Community categories asked for %d at a time\n",page);
        }
    }
    region=(uint32_t)grown;
    memcpy(image+0x15180,&region,4);
    const uint32_t pitch=w*4;
    if (ow!=w || oh!=h) {
        /* Display buffers above the render size (M-R13). The scene's pixel size (refraction: prize bubbles, glass) and
           ScriptRenderToTexture (the cardboard TVs' viewport) read the display size globals (0x1202b38/3c): their
           rip-relative reads now point at the render width/height immediates of 0x427a13/0x427a18 (patched to the
           render size above), as their template's "fixed" lines do. Checked against the original displacements. */
        static const struct { uint32_t at, original, value; } reads[]={
            {0x42e829,0xdd430b,0xffff91e7}, {0x42e840,0xdd42f8,0xffff91d5}, {0x430ce3,0xdd1e51,0xffff6d2d},
            {0x430cfe,0xdd1e3a,0xffff6d17}, {0x46d2ae,0xd95886,0xfffba762}, {0x46d2ba,0xd9587e,0xfffba75b}};
        int ok=1;
        for (size_t i=0;i<sizeof(reads)/sizeof(*reads);++i) {
            uint32_t v; memcpy(&v,image+reads[i].at,4);
            if (v!=reads[i].original) ok=0;
        }
        uint32_t heap; memcpy(&heap,image+0x5bf56,4);
        if (!ok || heap!=0x6a200000) {
            fprintf(stderr,"LBPPC_OUTPUT_RES: unexpected game code, the display stays at the render size\n");
            ow=w; oh=h;
        } else {
            for (size_t i=0;i<sizeof(reads)/sizeof(*reads);++i) memcpy(image+reads[i].at,&reads[i].value,4);
            /* The GPU heap grows for the larger display buffers as their run.py does ("heap:320": 320 MiB per extra
               1920x1080 of pixels above the larger of 1080p and the render size). */
            const double out_area=(double)ow*oh/(1920.0*1080.0), base=area>1.0 ? area : 1.0;
            const char *render_extra=getenv("LBPPC_RENDER_RES_EXTRA"); /* grows the heap itself (checks the original) */
            if (out_area>base && !(render_extra && render_extra[0]=='1')) {
                const uint64_t grown_heap=0x6a200000ull+(uint64_t)((out_area-base)*320.0)*0x100000ull;
                if (grown_heap<=0xffffffffull) { heap=(uint32_t)grown_heap; memcpy(image+0x5bf56,&heap,4); }
            }
            printf("Runtime: display buffers at %ux%u, scene at %ux%u (upscaled)\n",ow,oh,w,h);
        }
    }
    const uint32_t display_pitch=ow*4;
    memcpy(image+0x5bf85,&ow,4); memcpy(image+0x5bf93,&oh,4); memcpy(image+0x5bfa0,&display_pitch,4);
    for (size_t i=0;i<sizeof(texture16)/sizeof(*texture16);++i) {
        const uint16_t v=(uint16_t)(texture16[i].value==1920 ? w : h);
        memcpy(image+texture16[i].at,&v,2);
    }
    memcpy(image+0x424c8c,&pitch,4); memcpy(image+0x4271cb,&pitch,4); memcpy(image+0x424bf1,&h,4);
    /* LBPPC_RENDER_RES_MASK=bits (diagnostics): only the targets with their bit set are scaled. */
    const uint64_t mask=getenv("LBPPC_RENDER_RES_MASK") ? strtoull(getenv("LBPPC_RENDER_RES_MASK"),NULL,0) : ~0ull;
    /* LBPPC_RENDER_RES_SMALL=bits (diagnostics): also scale the fixed 1280x720 (1), 640x360 (2), 320x180 (4) targets. */
    const unsigned small=getenv("LBPPC_RENDER_RES_SMALL") ? (unsigned)strtoul(getenv("LBPPC_RENDER_RES_SMALL"),NULL,0) : 0;
    for (size_t i=0;i<sizeof(targets)/sizeof(*targets);++i) {
        if (!(mask>>i&1)) continue;
        if ((targets[i].w_at==0x427d1d && (small&1)) || (targets[i].w_at==0x427d3e && (small&2)) ||
            (targets[i].w_at==0x427d62 && (small&4))) {
            const uint32_t tw=(uint32_t)(((uint64_t)targets[i].w*w+960)/1920), th=(uint32_t)(((uint64_t)targets[i].h*h+540)/1080);
            memcpy(image+targets[i].w_at,&tw,4); memcpy(image+targets[i].h_at,&th,4);
            continue;
        }
        /* The 1280x720, 640x360 and 320x180 targets (0x427d1d, 0x427d3e, 0x427d62) keep their size: the game's own
           code copies photos, stickers made from them and costume icons out of them as pictures of exactly that size,
           and scaled up they came out sheared into slanted streaks (#14, #29). */
        if (targets[i].w_at==0x427d1d || targets[i].w_at==0x427d3e || targets[i].w_at==0x427d62) continue;
        uint32_t tw=(uint32_t)(((uint64_t)targets[i].w*w+960)/1920), th=(uint32_t)(((uint64_t)targets[i].h*h+540)/1080);
        /* The smaller targets (1280x720 and below at 1080p) grow with the size but never shrink below it: the game
           cuts a centred 256x256 square from one of them (0x4014f0, picked by the screen's height), and at 720p
           the 640x360 one became 427x240, the offset went negative and the copy read past it. */
        if (targets[i].w<1920) { if (tw<targets[i].w) tw=targets[i].w; if (th<targets[i].h) th=targets[i].h; }
        memcpy(image+targets[i].w_at,&tw,4); memcpy(image+targets[i].h_at,&th,4);
    }
    /* lbppc (merge step G4, launch A5): LittleBigPlanet 3 PC's render-size patch (patches/LittleBigPlanet3.xml) also
       scales five row pitches (1920*4, "Scale=w") beside targets above, and grows the Garlic (GPU) heap the video setup
       makes (0x6a200000 at 1080p, +320 MiB per extra 1920x1080 of pixels, "heap:320"). LBPPC_RENDER_RES_EXTRA=1 adds
       them (all checked against the 1080p bytes first, else none); off by default until A5 compares. */
    const char *extra=getenv("LBPPC_RENDER_RES_EXTRA");
    if (extra && extra[0]=='1') {
        static const uint32_t pitches[]={0x42713c,0x427153,0x424c68,0x424d41,0x424d47};
        int ok=1;
        for (size_t i=0;i<sizeof(pitches)/sizeof(*pitches);++i) {
            uint32_t v; memcpy(&v,image+pitches[i],4);
            if (v!=0x1e00) ok=0;
        }
        uint32_t heap; memcpy(&heap,image+0x5bf56,4);
        if (heap!=0x6a200000) ok=0;
        if (!ok) fprintf(stderr,"LBPPC_RENDER_RES_EXTRA: unexpected game code, not applied\n");
        else {
            for (size_t i=0;i<sizeof(pitches)/sizeof(*pitches);++i) memcpy(image+pitches[i],&pitch,4);
            const double more=area>1.0 ? area-1.0 : 0.0;
            const uint64_t grown_heap=0x6a200000ull+(uint64_t)(more*320.0)*0x100000ull;
            if (grown_heap<=0xffffffffull) { heap=(uint32_t)grown_heap; memcpy(image+0x5bf56,&heap,4); }
            printf("Runtime: render size extras (their patch): 5 row pitches, GPU heap %u MiB\n",heap>>20);
        }
    }
    printf("Runtime: rendering at %ux%u (aspect %.3f)\n",w,h,aspect);
}
/* lbppc: with a custom server (LBPPC_SERVER), the key LBP3 signs its requests and checks the server's replies with
 * (HMAC-SHA1, the X-Digest-A/B headers) becomes "CustomServerDigest", the one custom servers (Refresh, Lighthouse)
 * use, as PS3 patchers do. The game builds the 18-character key from three immediates in 0x1ec60 (CUSA00473 1.28;
 * checked against the original bytes, else nothing changes). */
static void custom_server_install(void) {
    const char *server=getenv("LBPPC_SERVER");
    if (!server || !*server) return;
    /* The replies are checked (0x222a0, X-Digest-A) with the same key kept as a string, at 0xe4aff1. */
    static const struct { uint32_t at; const char *original, *custom; } key[]={
        {0x1edb9,"C5S^FWw*","CustomSe"}, {0x1eda8,"8yIp3O%M","rverDige"}, {0x1edd6,"e!","st"},
        {0xe4aff1,"C5S^FWw*8yIp3O%Me!","CustomServerDigest"}
    };
    for (size_t i=0;i<sizeof(key)/sizeof(*key);++i)
        if (memcmp(image+key[i].at,key[i].original,strlen(key[i].original))) {
            fprintf(stderr,"LBPPC_SERVER: unexpected game code, the server's replies will not be accepted\n"); return;
        }
    for (size_t i=0;i<sizeof(key)/sizeof(*key);++i) memcpy(image+key[i].at,key[i].custom,strlen(key[i].custom));
    printf("Online: custom server %s\n",server);
}
/* Every language the game has text for. LBP3's language picker (0x2a05e0) takes the system language (BB_LANGUAGE),
   then keeps it only if the game's edition sold with it: the region table (0x12c8718) names the edition by its title
   (CUSA00473_00, the US one: English and French; Latin American Spanish and Brazilian Portuguese were CUSA00810's,
   the European languages CUSA00063's), and anything else falls back to English. Every edition carries all 22
   languages' text (the .trans files in gamedata/languages), so the edition check at 0x2a0706 (a switch on the region) becomes a
   jump to the picker's "accepted" path (0x2a07ab), which loads the language's own text. */
static void language_install(void) {
    static const unsigned char original[]={0x48,0x8d,0x0d,0x0b,0x80,0x02,0x01}; /* lea rcx, region (0x12c8718) */
    static const unsigned char accept[]={0xe9,0xa0,0x00,0x00,0x00,0x90,0x90};  /* jmp 0x2a07ab; nop; nop */
    if (memcmp(image+0x2a0706,original,sizeof(original))) {
        fprintf(stderr,"Language: unexpected game code, the edition's languages only\n");
        return;
    }
    memcpy(image+0x2a0706,accept,sizeof(accept));
}
/* #35: the voices of a language this copy has no recordings for. With its text, the language picker's table
   (0x130a510, 0x28 bytes a language) names a voice list, gamedata/audio/dialogue_<language>.gsub, which LBP3 loads at
   0x278909 (a GUID of 0: none) and which swaps every English line for the language's own. The US copy carries only
   the French recordings: in Spanish, Latin American Spanish, German and 12 more the main characters were silent, the
   lines being swapped for files that aren't there. The table is filled at start (0x2a4d00) from these constants;
   the lists scripts/quit_menu.py found mostly missing (LBPPC_VOICE_FALLBACK_GUIDS, from run.py) become 0, so those
   languages keep their text and speak with the English voices. A copy that has a language's recordings keeps them.
   LBPPC_VOICE_FALLBACK=0 leaves every list as it is. */
static void voice_fallback_install(void) {
    static const struct { uint32_t at, guid; const char *language; } list[]={
        {0xe1087c,950644,"Arabic"}, {0xe10880,950642,"Brazilian Portuguese"}, {0xe10884,146668,"Chinese"},
        {0xe10888,146710,"Danish"}, {0xe1088c,146712,"Dutch"}, {0xe10890,148502,"Finnish"}, {0xe10894,146714,"French"},
        {0xe10898,139972,"German"}, {0xe108a0,139973,"Italian"}, {0xe108a4,140031,"Japanese"},
        {0xe108a8,148503,"Korean"}, {0xe108ac,950646,"Latin American Spanish"}, {0xe108b0,148504,"Norwegian"},
        {0xe108b4,148191,"Polish"}, {0xe108b8,148505,"Portuguese"}, {0xe108bc,148506,"Russian"},
        {0xe108c0,146717,"Spanish"}, {0xe108c4,146719,"Swedish"}
    };
    const char *off=getenv("LBPPC_VOICE_FALLBACK"), *guids=getenv("LBPPC_VOICE_FALLBACK_GUIDS");
    if (off && !strcmp(off,"0")) { printf("Voices: every language's own voices (LBPPC_VOICE_FALLBACK=0)\n"); return; }
    if (!guids || !*guids) return;
    for (size_t i=0;i<sizeof(list)/sizeof(*list);++i) {
        uint32_t guid; memcpy(&guid,image+list[i].at,4);
        if (guid!=list[i].guid) { fprintf(stderr,"Voices: unexpected game data, every language's own voices\n"); return; }
    }
    char names[256]; size_t used=0; int count=0;
    names[0]=0;
    for (const char *p=guids;*p;) {
        char *end; const unsigned long guid=strtoul(p,&end,10);
        if (end==p) { ++p; continue; }
        p=end;
        for (size_t i=0;i<sizeof(list)/sizeof(*list);++i) {
            if (list[i].guid!=guid) continue;
            const uint32_t none=0;
            memcpy(image+list[i].at,&none,4);
            ++count;
            int n=snprintf(names+used,sizeof(names)-used,"%s%s",used ? ", " : "",list[i].language);
            if (n>0 && used+(size_t)n<sizeof(names)) used+=(size_t)n;
        }
    }
    /* The menu and tutorial narrator (gamedata/audio/<language>/lbp3_vo_new_ui_*.fsb, not in these lists) keeps
       the language: the US copy has those for every language, only the characters' lines are missing. */
    if (count) printf("Voices: English character voices for %d languages this copy has no character recordings for "
                      "(%s); the menu and tutorial narrator keeps the language\n",count,names);
}
/* Executable memory within 2 GiB of the image (for rel32 jumps and calls into stubs): any free 64 KiB, the space
   around the image being cut up by the GPU and network libraries. */
/* Stub memory reserved at start (stub_pool_reserve), below the image's load address (LBPPC_LOW_BASE) while that
   space is still free: later the graphics driver and other DLLs can take it, and the patches that found no block
   were left out (LBPPC_SIM_DIVIDE among them: the game then ran 60 world steps a second). */
enum { STUB_POOL=2u<<20 };
static unsigned char *stub_pool;
static size_t stub_pool_used;
static size_t hook_pool_used; /* the pool's other end: runtime_hook_memory, from the top down */
#ifdef _WIN32 /* called from the Windows start-up; on Linux the pool stays empty */
/* What the start test (--start-test) prints: how many places the reservation tried, the last error. */
static int stub_pool_tries;
static unsigned long stub_pool_error, stub_pool_protect_error;
static void stub_pool_reserve(void) {
    const char *base=getenv("LBPPC_LOW_BASE");
    const uintptr_t load=base ? (uintptr_t)strtoull(base,NULL,0) : 0;
    if (!load) return;
    /* LBPPC_TEST_STUB_SPACE=below (test): the space under the load address is taken first, as on the starts where
       the PEB and the first threads' TEBs (a 2 MiB reservation Windows places at random) sit there. */
    const char *space=getenv("LBPPC_TEST_STUB_SPACE");
    if (space && !strcmp(space,"below"))
        for (uintptr_t at=0x10000; at<load; at+=0x10000) VirtualAlloc((void *)at,0x10000,MEM_RESERVE,PAGE_NOACCESS);
    for (uintptr_t at=load>STUB_POOL ? load-STUB_POOL : 0x10000; !stub_pool && at>=0x10000; at-=0x10000) {
        ++stub_pool_tries;
        stub_pool=VirtualAlloc((void *)at,STUB_POOL,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
        if (!stub_pool) stub_pool_error=GetLastError();
    }
    /* Under the load address there are only 4 MiB, and in about 1 start in 10 (P3.1e: 19 of 200) Windows puts the
       PEB and the first TEBs (a 2 MiB reservation) at 0x200000, with small mappings in the rest: then the pool goes
       just above the load address. The image is placed later, at the first free space from there up
       (runtime_low_map), so it lands right after the pool, well within reach of rel32. */
    for (uintptr_t at=load; !stub_pool && at+STUB_POOL<=load+UINT64_C(0x40000000); at+=0x10000) {
        ++stub_pool_tries;
        stub_pool=VirtualAlloc((void *)at,STUB_POOL,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
        if (!stub_pool) stub_pool_error=GetLastError();
    }
    /* Security: no access until a block is handed out (near_image_alloc). */
    DWORD was;
    if (stub_pool && !VirtualProtect(stub_pool,STUB_POOL,PAGE_NOACCESS,&was)) stub_pool_protect_error=GetLastError();
}
/* The 60 fps / free camera hooks' memory (runtime_lbp3_60fps.c alloc_near), read-write, from the same pool: they are
   installed after the graphics driver has loaded, and this program's heaps, stacks and driver blocks all go into low
   memory (no high-entropy addresses, gpu/CMakeLists.txt), so by then nothing within reach of the image may be free.
   Page-sized, each block with a no-access page after it. NULL: no pool, too far, or full (the caller searches). */
void *runtime_hook_memory(size_t bytes) {
    const size_t take=((bytes+4095)&~(size_t)4095)+4096;
    if (!stub_pool || (uintptr_t)stub_pool-(uintptr_t)image+0x70000000u>=0xe0000000u) return NULL;
    if (stub_pool_used+hook_pool_used+take>STUB_POOL) return NULL;
    unsigned char *p=stub_pool+STUB_POOL-hook_pool_used-take;
    DWORD was;
    if (!VirtualProtect(p,take-4096,PAGE_READWRITE,&was)) return NULL;
    hook_pool_used+=take;
    return p;
}
/* One line at every start: where the patch code goes, or why there is no pool. */
static void stub_pool_report(void) {
    if (stub_pool)
        printf("Patches: code memory at %p (%u KiB), the image at %p\n",(void *)stub_pool,STUB_POOL/1024,(void *)image);
    else if (getenv("LBPPC_LOW_BASE"))
        printf("Patches: no code memory reserved near the image (%d places tried, error %lu); the image at %p\n",
               stub_pool_tries,stub_pool_error,(void *)image);
}
#endif
/* Security: patch code is written once, while the game is set up, and is then made read-only and executable
 * (stub_memory_seal), so nothing can write code there later. A block whose stub keeps data it changes while the
 * game runs (LBPPC_SIM_DIVIDE, research) stays writable (stub_keep_writable). */
enum { MAX_STUB_BLOCKS=64 };
static unsigned char *stub_blocks[MAX_STUB_BLOCKS];
static unsigned char stub_block_writable[MAX_STUB_BLOCKS];
static int stub_block_count, stub_memory_sealed;
static unsigned char *near_image_alloc_raw(void);
static const char *stub_alloc_step; /* which step of near_image_alloc_raw failed */
static unsigned long stub_alloc_error, stub_open_error;
static void *stub_alloc_low; /* what the runtime's low memory gave when it was out of reach */
static unsigned char *near_image_alloc(void) {
    unsigned char *p=near_image_alloc_raw();
    if (!p) {
        /* PLAN P3.1e, Ethan's decision: a start that cannot place its patches stops, with one line saying why, rather
           than a game running without them (Quit Game, the SPU NaN guard, exact math, LBPPC_SIM_DIVIDE, the
           render-resolution view, the game writers' hooks). */
        fprintf(stderr,"LBPPC: stopped at start: no memory for the game's patches within 2 GiB of the game's code "
                "(%s failed, error %lu; pool %p, %zu KiB used%s; image %p; low memory gave %p). Without the patches "
                "the game would run wrong, so it does not start. Start it again; if this repeats, restart the PC "
                "and send this log.\n",stub_alloc_step ? stub_alloc_step : "?",stub_alloc_error,(void *)stub_pool,
                stub_pool_used/1024,stub_open_error ? ", could not be opened" : "",(void *)image,stub_alloc_low);
        fflush(NULL);
#ifdef _WIN32
        TerminateProcess(GetCurrentProcess(),6); /* no destructors: GPU and audio threads are running */
#endif
        _exit(6);
    }
    if (stub_block_count<MAX_STUB_BLOCKS) stub_blocks[stub_block_count++]=p;
    if (stub_memory_sealed) fputs("Patches: code memory allocated after it was made read-only (left writable)\n",stderr);
    return p;
}
/* (stub_keep_writable went with LBPPC_SIM_DIVIDE, merge step X1; stub_block_writable stays for a stub that needs it.) */
static void stub_memory_seal(void) {
    int sealed=0, kept=0;
    for (int i=0;i<stub_block_count;++i) {
        DWORD was;
        if (stub_block_writable[i]) { ++kept; continue; }
        if (VirtualProtect(stub_blocks[i],65536,PAGE_EXECUTE_READ,&was)) ++sealed;
        else fprintf(stderr,"Patches: could not make code memory at %p read-only (%lu)\n",(void *)stub_blocks[i],
                     (unsigned long)GetLastError());
    }
    FlushInstructionCache(GetCurrentProcess(),NULL,0);
    stub_memory_sealed=1;
    printf("Patches: %d blocks of patch code read-only%s\n",sealed,kept ? ", research switches keep theirs writable" : "");
}
static unsigned char *near_image_alloc_raw(void) {
    unsigned char *p=NULL;
    stub_alloc_step=NULL;
    /* LBPPC_TEST_STUB_SPACE=none (test): no patch memory anywhere, to see the start stop (near_image_alloc). */
    const char *space=getenv("LBPPC_TEST_STUB_SPACE");
    if (space && !strcmp(space,"none")) { stub_alloc_step="the test switch LBPPC_TEST_STUB_SPACE=none"; return NULL; }
    if (stub_pool && !stub_open_error && stub_pool_used+hook_pool_used+65536<=STUB_POOL &&
        (uintptr_t)stub_pool-(uintptr_t)image+0x70000000u<0xe0000000u) {
        p=stub_pool+stub_pool_used;
        DWORD was;
        if (VirtualProtect(p,65536,PAGE_EXECUTE_READWRITE,&was)) {
            stub_pool_used+=65536;
            return p;
        }
        /* Not the end: the searches below may still find a block (0.1.4 gave up here). */
        stub_open_error=GetLastError() ? GetLastError() : 1; /* the pool is not tried again */
        fprintf(stderr,"Patches: the pool at %p could not be opened (error %lu); searching near the image\n",
                (void *)p,stub_open_error);
        p=NULL;
    }
    /* Then the runtime's low memory: it hands out the space above the image (LBPPC_LOW_BASE). */
    void *low=runtime_low_map(65536,PROT_READ|PROT_WRITE|PROT_EXEC);
    if (low && (uintptr_t)low-(uintptr_t)image<0x70000000) return (unsigned char *)low;
    stub_alloc_low=low;
    const uintptr_t past=((uintptr_t)image+image_size_hint+0xffff)&~(uintptr_t)0xffff;
    for (uintptr_t at=past; !p && at<(uintptr_t)image+0x70000000; at+=0x10000)
        p=VirtualAlloc((void *)at,65536,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    if (p) return p;
    for (uintptr_t at=((uintptr_t)image-0x10000000)&~(uintptr_t)0xffff;
         !p && (uintptr_t)image>0x70000000 && at>(uintptr_t)image-0x70000000; at-=0x10000000)
        p=VirtualAlloc((void *)at,65536,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    for (uintptr_t at=((uintptr_t)image+0x08000000)&~(uintptr_t)0xffff; !p && at<(uintptr_t)image+0x70000000; at+=0x01000000)
        p=VirtualAlloc((void *)at,65536,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    for (uintptr_t at=0x10000; !p && at+65536<=(uintptr_t)image; at+=0x10000)
        p=VirtualAlloc((void *)at,65536,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    if (!p) { stub_alloc_step="every search outside the pool"; stub_alloc_error=GetLastError(); }
    return p;
}
/* (merge step X1, decision E10: LBPPC_SIM_DIVIDE, LBPPC_UNCAP_TRIGGER and the animation step fix are gone; the call at
 * 0xb2aa belongs to LittleBigPlanet 3 PC's 60 fps / free camera stub, runtime_lbp3_60fps.c, docs/merge/CLASH.md.) */
/* LBPPC_ARENA_MON=1 (diagnostics): LBP3's per-frame arena (used at 0x118ffc8, capacity at 0x118ffd0), sampled
 * every millisecond: the peak and the number of resets each second. */
static DWORD WINAPI arena_monitor(LPVOID arg) {
    (void)arg;
    volatile uint32_t *used=(volatile uint32_t *)(image+0x118ffc8), *cap=(volatile uint32_t *)(image+0x118ffd0);
    for (;;) {
        uint32_t peak=0, last=0, resets=0;
        ULONGLONG end=GetTickCount64()+1000;
        while (GetTickCount64()<end) {
            uint32_t u=*used;
            if (u>peak) peak=u;
            if (u<last) ++resets;
            last=u;
            Sleep(1);
        }
        printf("ARENA peak %u of %u (%.0f%%), %u resets\n",peak,*cap,*cap ? 100.0*peak/ *cap : 0.0,resets);
    }
    return 0;
}
/* lbppc: spu.prx's job at 0x47960 places each point as its rest position plus a weighted average of up to four
 * influences, divided by the sum of their weights (vrcpps at 0x481d4). On a frame without a world step
 * (LBPPC_SIM_DIVIDE) a point can have no weight: 1/0, and the point, its object's sort key and then the draw list
 * go NaN. As the game already does for NaN influences (0x4817e), a NaN result keeps the rest position (xmm6):
 * 0x481fc vaddps xmm0,xmm6,xmm0 and 0x48200 vblendps $8,xmm6,xmm0,xmm0 move to a stub that adds
 * vcmpunordps xmm1,xmm0,xmm0; vblendvps xmm0,xmm0,xmm6,xmm1 between them (xmm1 is free there).
 * LBPPC_SPU_NAN_GUARD=1, or with LBPPC_SIM_DIVIDE. */
static void spu_nan_guard_install(void) {
    const char *spec=getenv("LBPPC_SPU_NAN_GUARD");
    if (!spec || spec[0]!='1') return; /* (was also on with LBPPC_SIM_DIVIDE, removed in merge step X1) */
    enum { SITE=0x17081fc, BACK=0x1708206 };
    static const unsigned char original[]={0xc5,0xc8,0x58,0xc0, 0xc4,0xe3,0x79,0x0c,0xc6,0x08};
    if (memcmp(image+SITE,original,sizeof(original))) { fprintf(stderr,"SPU NaN guard: unexpected game code, not applied\n"); return; }
    unsigned char *s=near_image_alloc();
    if (!s) { fputs("SPU NaN guard: no memory near the image\n",stderr); return; }
    static const unsigned char guard[]={
        0xc5,0xc8,0x58,0xc0,                    /* vaddps xmm0,xmm6,xmm0 */
        0xc5,0xf8,0xc2,0xc8,0x03,               /* vcmpunordps xmm1,xmm0,xmm0 */
        0xc4,0xe3,0x79,0x4a,0xc6,0x10,          /* vblendvps xmm0,xmm0,xmm6,xmm1 */
        0xc4,0xe3,0x79,0x0c,0xc6,0x08,          /* vblendps xmm0,xmm0,xmm6,8 */
        0xff,0x25,0x00,0x00,0x00,0x00};         /* jmp [rip+0] */
    memcpy(s,guard,sizeof(guard));
    const uint64_t back=(uint64_t)(uintptr_t)(image+BACK);
    memcpy(s+sizeof(guard),&back,8);
    const int32_t rel=(int32_t)((intptr_t)s-(intptr_t)(image+SITE+5));
    image[SITE]=0xe9; memcpy(image+SITE+1,&rel,4);
    memset(image+SITE+5,0x90,sizeof(original)-5);
    printf("SPU NaN guard: on (stub at %p)\n",(void *)s);
}
/* lbppc test (#43 E7): spu.prx's wind decode (0xc7c0) reads the GPU's 64x32x16 wind field as signed bytes times
 * 1/60 into three float grids, and skips a texel whose x, y, z bytes are all 0 (je at 0xc7ca), leaving that grid
 * cell as it was. LBPPC_WIND_ZERO_STORES=1 removes the skip, so a zero texel stores 0 (no wind) there. */
static void wind_zero_stores_install(void) {
    const char *spec=getenv("LBPPC_WIND_ZERO_STORES");
    if (!spec || spec[0]!='1') return;
    enum { SITE=0x16cc7c3 };
    static const unsigned char original[]={0x41,0xf7,0xc6,0xff,0xff,0xff,0x00, 0x74,0x42};
    if (memcmp(image+SITE,original,sizeof(original))) { fprintf(stderr,"Wind zero stores: unexpected game code, not applied\n"); return; }
    image[SITE+7]=0x66; image[SITE+8]=0x90; /* je -> 2-byte nop */
    printf("Wind zero stores: on\n");
}
/* lbppc test (#43, A6): the fluid force job's constant term a (spu.prx +0xc090: cell += a + b*T) is built by the
 * game at 0x933389 as (the sim's field +0, -15.0) times its step argument (0.0083333): -0.125. LBPPC_FLUID_A_ZERO=1
 * makes that multiply a zero (vxorps), so the job adds only b*T: shows whether this term is the particles' drift. */
static void fluid_a_zero_install(void) {
    /* LBPPC_FLUID_A=<float> (#43 A7 forcing test): a is that value instead. The multiply and its store to the
     * local (vmulss xmm0,xmm0,[rbx]; vmovss [rbp-0xc],xmm0; 9 bytes) become mov dword [rbp-0xc],imm32 and a
     * 2-byte nop; the call below reloads xmm0 from that local. */
    const char *force=getenv("LBPPC_FLUID_A");
    if (force && *force) {
        enum { AT=0x933389 };
        static const unsigned char before[]={0xc5,0xfa,0x59,0x03, 0xc5,0xfa,0x11,0x45,0xf4};
        if (memcmp(image+AT,before,sizeof(before))) { fprintf(stderr,"Fluid a: unexpected game code, not applied\n"); return; }
        const float a=strtof(force,NULL);
        unsigned char patch[9]={0xc7,0x45,0xf4,0,0,0,0, 0x66,0x90};
        memcpy(patch+3,&a,4);
        memcpy(image+AT,patch,sizeof(patch));
        printf("Fluid a: %g\n",(double)a);
        return;
    }
    const char *spec=getenv("LBPPC_FLUID_A_ZERO");
    if (!spec || spec[0]!='1') return;
    enum { SITE=0x933389 };
    static const unsigned char original[]={0xc5,0xfa,0x59,0x03}, zero[]={0xc5,0xf8,0x57,0xc0};
    if (memcmp(image+SITE,original,sizeof(original))) { fprintf(stderr,"Fluid a zero: unexpected game code, not applied\n"); return; }
    memcpy(image+SITE,zero,sizeof(zero));
    printf("Fluid a zero: on\n");
}
static void guards_install(void) {
    spu_nan_guard_install();
    wind_zero_stores_install();
    fluid_a_zero_install();
    if (getenv("LBPPC_ARENA_MON")) CloseHandle(CreateThread(NULL,0,arena_monitor,NULL,0,NULL));
}
/* lbppc: Quit Game in the pause menu. scripts/quit_menu.py makes the menu's Good Grief! button ask the script native
 * LAMS.Translate (0x839aa0) for two keys of ours; its text lookup (0x7e3490, a key to UTF-16 text) answers them here.
 * QUIT_LABEL is the button's text. QUIT_ACTION is a press: the first arms it ("Press again to quit", for 3 seconds), the
 * second closes the game as the window's close button does, once no save data is mounted (a save being written is
 * finished first, for up to 15 seconds). */
#define QUIT_LABEL 0x4C425051
#define QUIT_ACTION 0x4C425058
static ABI const uint16_t *(*quit_menu_lookup)(int32_t key);
static volatile LONG64 quit_armed_until;
static volatile LONG quit_started;
static DWORD WINAPI quit_menu_thread(void *unused) {
    (void)unused;
    for (int waited=0; runtime_savedata_mounted() && waited<1500; ++waited) Sleep(10);
    puts("Runtime: Quit Game chosen in the pause menu");
    fflush(stdout);
    bbgpu_request_quit();
    return 0;
}
/* merge M-R12 (diagnostics, LBPPC_TRANSLATE_TRACE=1): which texts the menus show, without pictures. Per half second, the
 * number of distinct LAMS.Translate keys asked and an order-free signature of them; a line when that changes (a screen
 * opened or closed, the cursor moved onto a line with its own text). Keys and counts only. */
static int translate_trace=-1;
static pthread_mutex_t translate_trace_lock=PTHREAD_MUTEX_INITIALIZER;
static void translate_trace_note(int32_t key, LONG64 now) {
    static uint32_t seen[512];
    static LONG64 window;
    static unsigned count, last_count;
    static uint32_t signature, last_signature;
    pthread_mutex_lock(&translate_trace_lock);
    if (now/500!=window) {
        if (window && (count!=last_count || signature!=last_signature)) {
            printf("Translate trace: %u keys, set %08x\n",count,signature);
            fflush(stdout);
        }
        last_count=count; last_signature=signature;
        count=0; signature=0; window=now/500;
        memset(seen,0,sizeof(seen));
    }
    const uint32_t k=(uint32_t)key|1u; /* 0 marks an empty slot */
    for (uint32_t i=(k*2654435761u)>>23, probes=0; probes<512; i=(i+1)&511, ++probes) {
        if (seen[i]==k) break;
        if (!seen[i]) { seen[i]=k; ++count; signature^=k*2654435761u; break; }
    }
    pthread_mutex_unlock(&translate_trace_lock);
}
static ABI const uint16_t *quit_menu_translate(int32_t key) {
    static const uint16_t label[]=u"Quit Game", confirm[]=u"Press again to quit", empty[]=u"";
    const LONG64 now=(LONG64)GetTickCount64();
    if (translate_trace) {
        if (translate_trace<0) { const char *t=getenv("LBPPC_TRANSLATE_TRACE"); translate_trace=t && t[0]=='1'; }
        if (translate_trace) translate_trace_note(key,now);
    }
    /* The PC settings button of the Settings screen (scripts/settings_menu.py) asks through the same lookup. */
    const uint16_t *pc_settings=bbgpu_settings_menu_text(key);
    if (pc_settings) return pc_settings;
    if (key==QUIT_LABEL) {
        /* merge M-R12: once a session, so a log shows the pause menu with the edited script was drawn (the menu asks
         * for its texts when it lays itself out, not every frame: openings cannot be counted from here). */
        static volatile LONG shown;
        if (!InterlockedExchange(&shown,1)) { puts("Quit Game: shown in the pause menu"); fflush(stdout); }
        return quit_armed_until>now ? confirm : label;
    }
    if (key!=QUIT_ACTION) return quit_menu_lookup(key);
    if (quit_armed_until<=now) {
        quit_armed_until=now+3000;
        puts("Quit Game: pressed once (a second press within 3 s quits)");
        fflush(stdout);
    }
    else if (!InterlockedExchange(&quit_started,1)) CloseHandle(CreateThread(NULL,0,quit_menu_thread,NULL,0,NULL));
    return empty;
}
static void quit_menu_install(void) {
    const uint64_t site=0x839ac3, lookup=0x7e3490;
    int32_t rel;
    memcpy(&rel,image+site+1,4);
    if (image[site]!=0xe8 || site+5+(int64_t)rel!=lookup) {
        /* The executable isn't LittleBigPlanet 3 1.28 (US), which every patch here is made for: stop with a message the
         * player can act on, rather than at the first system call that version makes and this one doesn't. Often a
         * merge that took the update's param.sfo but kept the base game's eboot.bin. */
        fputs("LBPPC: this copy's eboot.bin isn't LittleBigPlanet 3 version 1.28 (US). LBPPC runs only that version: "
              "open the launcher and use Set up... to add the 1.28 update to your game folder.\n",stderr);
        exit(3);
    }
    unsigned char *s=near_image_alloc();
    if (!s) { fputs("Quit Game: no memory near the image\n",stderr); return; }
    /* jmp [rip+0] to quit_menu_translate */
    const uint64_t target=(uint64_t)(uintptr_t)quit_menu_translate;
    s[0]=0xff; s[1]=0x25; memset(s+2,0,4); memcpy(s+6,&target,8);
    quit_menu_lookup=(ABI const uint16_t *(*)(int32_t))(uintptr_t)(image+lookup);
    rel=(int32_t)((intptr_t)s-(intptr_t)(image+site+5));
    memcpy(image+site+1,&rel,4);
}
/* lbppc (diagnostics, online): the friends the pause menu's Friends page lists (PartyManagement.GatherFriendData): the
 * game's friend array, 0x184-byte entries at [[0x130d5b8+0x38]+0x70], their count at +0x78. An entry is listed unless
 * its state (+0xa4) is 3. The Friends page (Start_Menu.GetFriendStatus) shows only state 2 (in LBP3) and 1 (online), and
 * hides state 2 when the wrong-version byte (+0xfc) is set: 0x38b9d0 sets it when the friend's presence gameData (copied
 * to +0x104, 128 bytes) does not start with 0x9?. Logged whenever it changes: each entry's leading text, state, the
 * wrong-version byte and gameData's first bytes. */
static DWORD WINAPI friend_log_thread(void *unused) {
    (void)unused;
    char last[2048]="";
    for (;;) {
        Sleep(5000);
        uint64_t manager=0, array=0; int32_t count=0;
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),image+0x130d5b8+0x38,&manager,8,&got) || !manager) continue;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(manager+0x70),&array,8,&got) ||
            !ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(manager+0x78),&count,4,&got)) continue;
        char line[2048];
        int n=snprintf(line,sizeof(line),"Friends (menu): %d", count);
        for (int32_t i=0; i<count && i<16 && array && n<(int)sizeof(line)-80; ++i) {
            unsigned char entry[0x184];
            if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(array+(uint64_t)i*0x184),entry,sizeof(entry),&got)) break;
            char text[24]; int t=0;
            for (int k=0; k<64 && t<20; ++k) if (entry[k]>=0x20 && entry[k]<0x7f) text[t++]=(char)entry[k]; else if (t) break;
            text[t]=0;
            int32_t state; memcpy(&state,entry+0xa4,4);
            n+=snprintf(line+n,sizeof(line)-n,"; '%s' state %d flag %u data %02x%02x%02x%02x",text,state,entry[0xfc],
                        entry[0x104],entry[0x105],entry[0x106],entry[0x107]);
        }
        if (strcmp(line,last)) { puts(line); fflush(stdout); snprintf(last,sizeof(last),"%s",line); }
    }
    return 0;
}
static void friend_log_install(void) {
    /* LBPPC_FRIENDS_LOG=1 (launcher Debug page: "Friends menu log", off by default), online only. */
    const char *npid=getenv("BB_SHADNET_NPID"), *wanted=getenv("LBPPC_FRIENDS_LOG");
    if (npid && *npid && wanted && wanted[0]=='1') CloseHandle(CreateThread(NULL,0,friend_log_thread,NULL,0,NULL));
}
/* lbppc (diagnostics, online, with LBPPC_POS_LOG=1): the game's network messages, by type, every 5 s. The dispatcher
 * (0x3add00) first checks a message (0x379ab0, called at 0x3add96; it drops the message when that fails), then decodes
 * its header (0x3ac550 at 0x3addec; the type is the first dword) and calls the handler registered for that type
 * (0x247a04 on: 0x3d the sync check, 0x39, 0x36, 0x35, 0x2c, 0x2e, 0x4d, 0x55, 0x6d). Logged: messages passing and
 * failing the check, and each type's count, to tell what a co-op guest stops receiving after a Pod load. */
enum { NET_CHECK_SITE=0x3add96, NET_CHECK=0x379ab0, NET_HEADER_SITE=0x3addec, NET_HEADER=0x3ac550 };
static ABI uint64_t (*net_check)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
static ABI uint64_t (*net_header)(uint64_t,uint64_t);
static volatile LONG net_passed, net_failed, net_types[128];
static volatile LONG64 net_last_log;
/* The dispatcher's r13 (who sent the message), stored by the hook's stub before it jumps to net_header_hook. */
static volatile uint64_t net_sender;
static void net_log_maybe(void) {
    const LONG64 now=(LONG64)GetTickCount64();
    LONG64 last=net_last_log;
    if (now-last<5000 || InterlockedCompareExchange64(&net_last_log,now,last)!=last) return;
    char line[1024];
    int n=snprintf(line,sizeof(line),"Net: last 5 s: %ld messages passed the check, %ld failed; by type:",
                   InterlockedExchange(&net_passed,0),InterlockedExchange(&net_failed,0));
    for (int i=0;i<128 && n<(int)sizeof(line)-16;++i) {
        const LONG c=InterlockedExchange(&net_types[i],0);
        if (c) n+=snprintf(line+n,sizeof(line)-n," %02x:%ld",i,c);
    }
    puts(line);
    fflush(stdout);
}
static ABI uint64_t net_check_hook(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e,uint64_t f) {
    const uint64_t r=net_check(a,b,c,d,e,f);
    InterlockedIncrement((r&0xff) ? &net_passed : &net_failed);
    net_log_maybe();
    return r;
}
static ABI uint64_t net_header_hook(uint64_t header,uint64_t b) {
    const uint64_t r=net_header(header,b);
    const uint32_t type=*(const uint32_t *)(uintptr_t)header;
    InterlockedIncrement(&net_types[type&127]);
    /* The one-off messages (not 0x0f, sent every frame, nor 0x3d, the sync check), each: time, world frame, sender,
     * size and first bytes of the message (the dispatcher's buffer: pointer at header-0x38, size at header-0x30). */
    if (type!=0x0f && type!=0x3d) {
        const unsigned char *data=*(const unsigned char *const *)(uintptr_t)(header-0x38);
        const uint32_t size=*(const uint32_t *)(uintptr_t)(header-0x30);
        char from[24]={0}, hex[3*48+1]={0};
        const char *sender=(const char *)(uintptr_t)net_sender;
        for (int i=0,k=0;i<20 && sender;++i) {
            char c;
            if (!read_guest((uint64_t)(uintptr_t)(sender+i),&c,1)) break;
            if (c>=0x21 && c<0x7f) from[k++]=c; else if (k) break;
        }
        for (uint32_t i=0;i<size && i<48 && data;++i) {
            unsigned char b;
            if (!read_guest((uint64_t)(uintptr_t)(data+i),&b,1)) break;
            snprintf(hex+3*i,4,"%02x ",b);
        }
        printf("Net: %llu ms, frame %llu: type %02x from '%s', %u bytes: %s\n",(unsigned long long)GetTickCount64(),
               (unsigned long long)sync_last_frame,type,from,size,hex);
    }
    return r;
}
static int net_hook_call(unsigned char *stub,uint64_t site,uint64_t callee,void *hook) {
    int32_t rel;
    memcpy(&rel,image+site+1,4);
    if (image[site]!=0xe8 || site+5+(int64_t)rel!=callee) return 0;
    const uint64_t target=(uint64_t)(uintptr_t)hook;
    stub[0]=0xff; stub[1]=0x25; memset(stub+2,0,4); memcpy(stub+6,&target,8);
    rel=(int32_t)((intptr_t)stub-(intptr_t)(image+site+5));
    memcpy(image+site+1,&rel,4);
    return 1;
}
/* lbppc: LittleBigPlanet 2 content (the pause menu's LBP2 unlocks, #18). The script's HasLBP2(part) (0x822bc0) calls
 * 0x7d8d90: true when the player's server profile says LBP2 (clientsConnected/lbp2, record byte 0x3b) and the pin for
 * that part has progress (0x4f9040 on the pin table at player+0x1b0; parts 2, 4, 8, 16, 32, 64 each have their own
 * pin). Each part asked about is logged once with its answer, and again if the answer changes. */
enum { HAS_LBP2_SITE=0x822bcb, HAS_LBP2=0x7d8d90 };
static ABI uint64_t (*has_lbp2)(uint64_t);
static ABI uint64_t has_lbp2_hook(uint64_t part) {
    /* lbppc: every part answered yes (Ethan's decision, 2026-11-15): the "Unlock LittleBigPlanet 2 Content" import in
     * Settings > My Unlocks brings in the objects collected by playing LBP2's story (free rewards, not sold DLC; paid
     * LBP2 packs stay with the player's installed DLC). On PS4 the pins came from LBP2 progress synced over PSN, which
     * no player has now. No pins are made: nothing is added to profiles or the server. LBPPC_LBP2_ALL=0: the game's
     * own answer. */
    static int all=-1;
    if (all<0) all=!(getenv("LBPPC_LBP2_ALL") && getenv("LBPPC_LBP2_ALL")[0]=='0');
    const uint64_t r=all ? 1 : has_lbp2(part);
    static int answer[128];  /* 0 not asked yet, 1 no, 2 yes */
    const unsigned slot=(unsigned)part&127, now=(r&0xff) ? 2u : 1u;
    if ((unsigned)answer[slot]!=now) {
        answer[slot]=(int)now;
        static const struct { unsigned part; uint32_t pin; } pins[]={{2,0xf42e56e2u},{4,0xf6070765u},{8,0xee17f3deu},
                                                                     {16,0x87f15c41u},{32,0xb2ad2759u},{64,0xc903e850u}};
        uint32_t pin=0;
        for (unsigned k=0;k<sizeof(pins)/sizeof(pins[0]);++k) if (pins[k].part==(unsigned)part) pin=pins[k].pin;
        printf("LBP2 content: part %llu (pin %#010x) %s\n",(unsigned long long)part,pin,now==2 ? "unlocked" : "locked");
        fflush(stdout);
    }
    return r;
}
static void lbp2_log_install(void) {
    unsigned char *s=near_image_alloc();
    if (!s) return;
    has_lbp2=(ABI uint64_t (*)(uint64_t))(uintptr_t)(image+HAS_LBP2);
    if (!net_hook_call(s,HAS_LBP2_SITE,HAS_LBP2,(void *)has_lbp2_hook))
        printf("LBP2 content: check not logged (unexpected game code)\n");
}
static void net_log_install(void) {
    const char *npid=getenv("BB_SHADNET_NPID"), *wanted=getenv("LBPPC_POS_LOG");
    if (!npid || !*npid || !wanted || wanted[0]!='1') return;
    unsigned char *s=near_image_alloc();
    if (!s) return;
    net_check=(ABI uint64_t (*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))(uintptr_t)(image+NET_CHECK);
    net_header=(ABI uint64_t (*)(uint64_t,uint64_t))(uintptr_t)(image+NET_HEADER);
    /* The header hook's stub first stores r13 (the sender) in net_sender: mov r11, &net_sender; mov [r11], r13. */
    unsigned char *h=s+16;
    const uint64_t slot=(uint64_t)(uintptr_t)&net_sender;
    h[0]=0x49; h[1]=0xbb; memcpy(h+2,&slot,8); h[10]=0x4d; h[11]=0x89; h[12]=0x2b;
    const int ok=net_hook_call(s,NET_CHECK_SITE,NET_CHECK,(void *)net_check_hook) &&
                 net_hook_call(h+13,NET_HEADER_SITE,NET_HEADER,(void *)net_header_hook);
    if (ok) { /* the call goes to the r13 store, which falls through to the jump */
        int32_t rel=(int32_t)((intptr_t)h-(intptr_t)(image+NET_HEADER_SITE+5));
        memcpy(image+NET_HEADER_SITE+1,&rel,4);
    }
    printf("Net: message log %s\n",ok ? "on" : "not added (unexpected game code)");
}
/* lbppc: Create mode's thermometer. A level has 37 budgets (0x14 bytes each at meter+0x10: limit +4, used +8, flags
 * +0xc, counted again +0x10, in use +0x11); the bar shows the fullest, and those with flag 0x10 stop placing, saving
 * over the limit and changing mode. 0x74af60 fills in the limits (from limits_settings.lmt) when a level starts, and
 * every check compares with that copy. LBPPC_LEVEL_LIMITS=N (percent, 100 = the game's own; 10 to 800) scales the
 * memory, shape and streaming budgets there. Offline only: online, both games must agree on what fits.
 * Shape pieces stop at METER_MAX_SHAPES whatever the percentage: the collision step (0x7a010) has room for 0x2800 (10240)
 * shapes and gathers them in batches of a tenth of the objects; the batch that does not fit and all after it get no
 * collision, fall through the floor and are deleted below the level.
 * Players choose it in PC Settings (Game, "Create mode limit": lbppc.ini create_limit, 100 or 150); the variable wins.
 * LBPPC_LEVEL_LIMITS_LOG=1 prints the enforced budgets every 5 seconds, =2 the others too. */
enum { METER_INIT=0x74af60, METER_INIT_SITE=0x18efbd, METER_UPDATE=0x74c310, METER_UPDATE_SITE=0x19440a,
       METER_UPDATE_SITE2=0x2553cb, METER_BUDGETS=37, METER_MAX_SHAPES=9900, METER_MOST_SHAPES=10200,
       METER_OWN_SHAPES=6600, METER_LAG_MS=250, METER_EMIT=0x149440, METER_EMIT_SITE=0x14bfe1 };
typedef struct { uint32_t type, limit, used, flags; uint8_t stale, active, pad[2]; } MeterBudget;
_Static_assert(sizeof(MeterBudget)==0x14,"meter budget size");
static ABI void (*meter_init)(uint64_t,uint64_t);
static ABI void (*meter_update)(uint64_t,uint64_t,uint32_t,uint32_t);
static unsigned meter_percent=100;
static struct { uint32_t before, biggest; int made; } meter_copies; /* see meter_room_hook */
static const char *const meter_names[METER_BUDGETS]={[1]="stickers",[2]="decorations",
    [3]="physics vertices",[4]="shape pieces",[5]="shapes",[6]="moving shapes",[7]="objects",[8]="joints",[9]="enemies",
    [10]="switches",[11]="mesh vertices",[16]="user pictures",[25]="level memory",
    [26]="graphics (unmapped)",[27]="graphics (mapped)",[28]="graphics (local)",[29]="sequencers",[30]="voice",
    [31]="motion recording",[32]="crossplay",[33]="objects in one area",[34]="connected objects",[35]="massive islands"};
static ABI void meter_init_hook(uint64_t meter,uint64_t world) {
    const int fresh=*(int32_t *)(uintptr_t)(meter+0x334)<1;
    meter_init(meter,world);
    if (fresh) memset(&meter_copies,0,sizeof(meter_copies));
    if (!fresh || meter_percent==100) return;
    static const uint8_t scaled[]={4,16,25,26,27,28,29,33,34,35};
    MeterBudget *b=*(MeterBudget **)(uintptr_t)(meter+0x10);
    for (size_t i=0;i<sizeof(scaled);++i)
        if (b[scaled[i]].active) b[scaled[i]].limit=(uint32_t)((uint64_t)b[scaled[i]].limit*meter_percent/100);
    if (b[4].limit>METER_MAX_SHAPES) b[4].limit=METER_MAX_SHAPES;
    printf("Level limits: %u%% of the game's own\n",meter_percent); fflush(stdout);
}
static ABI void meter_update_hook(uint64_t meter,uint64_t world,uint32_t create,uint32_t d) {
    meter_update(meter,world,create,d);
    if (*(int32_t *)(uintptr_t)(meter+0x334)<1) return;
    const MeterBudget *b=*(const MeterBudget **)(uintptr_t)(meter+0x10);
    if (meter_copies.made && b[4].used>meter_copies.before) {
        if (b[4].used-meter_copies.before>meter_copies.biggest) meter_copies.biggest=b[4].used-meter_copies.before;
        meter_copies.made=0;
    }
    static int logged=-1;
    static uint64_t next;
    if (logged<0) { const char *v=getenv("LBPPC_LEVEL_LIMITS_LOG"); logged=v && (*v=='1' || *v=='2') ? *v-'0' : 0; }
    const uint64_t now=GetTickCount64();
    if (!logged || now<next) return;
    next=now+5000;
    const int all=logged==2;
    printf("Level limits: %s",(create&0xff) ? "create" : "play");
    for (int i=0;i<METER_BUDGETS;++i)
        if (b[i].active && ((b[i].flags&0x10) || all) && b[i].limit)
            printf("; %s %u/%u (%.1f%%)",meter_names[i] ? meter_names[i] : "?",b[i].used,b[i].limit,
                   100.0*b[i].used/b[i].limit);
    printf("\n"); fflush(stdout);
}
static int meter_hook_site(uint64_t site,uint64_t callee,void *hook) { /* a call or a tail jump */
    int32_t rel;
    memcpy(&rel,image+site+1,4);
    if ((image[site]!=0xe8 && image[site]!=0xe9) || site+5+(int64_t)rel!=callee) return 0;
    unsigned char *stub=near_image_alloc();
    if (!stub) return 0;
    const uint64_t target=(uint64_t)(uintptr_t)hook;
    stub[0]=0xff; stub[1]=0x25; memset(stub+2,0,4); memcpy(stub+6,&target,8);
    rel=(int32_t)((intptr_t)stub-(intptr_t)(image+site+5));
    memcpy(image+site+1,&rel,4);
    return 1;
}
/* Emitters (and the game's other copies made while playing) ask 0x194380(world, cost) first, which looks at the memory
 * budgets only (25 to 28), not at shape pieces. The game's own 6600 leaves the collision step 3640 shapes for them; a level
 * at METER_MAX_SHAPES leaves 340. So past the game's own limit they also wait while the level's pieces plus the copy's would
 * pass METER_MOST_SHAPES: the game skips the copy, as when its memory is full. An emitter (0x149440) has its copy ready
 * when it asks (the cost is emitter+0xec, the copy's parts at +0xd8). The level is counted a few steps later, so what
 * emitters really made in the last METER_LAG_MS (they return the copy, or 0 when something is in its way) counts as well.
 * For the other copies the most that one has added in this level stands in. */
static ABI uint64_t (*meter_room)(uint64_t,const uint32_t *);
static ABI uint64_t (*meter_emit)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
static uint32_t meter_asked; /* the pieces of the copy an emitter asked room for, 0 if refused */
static uint32_t meter_recent(uint32_t add) { /* pieces emitted in the last one to two METER_LAG_MS */
    static uint64_t slot;
    static uint32_t made[2];
    const uint64_t now=GetTickCount64()/METER_LAG_MS;
    if (now!=slot) { made[1]=now==slot+1 ? made[0] : 0; made[0]=0; slot=now; }
    made[0]+=add;
    return made[0]+made[1];
}
static uint64_t meter_room_for(uint64_t world,const uint32_t *cost,uint32_t pieces) {
    const MeterBudget *b=*(const MeterBudget **)(uintptr_t)(world+0xad0+0x10);
    const uint32_t used=b[4].used;
    if (!(meter_room(world,cost)&0xff)) return 0;
    if (used>METER_OWN_SHAPES && used+meter_recent(0)+pieces>METER_MOST_SHAPES) return 0;
    return 1;
}
static ABI uint64_t meter_room_hook(uint64_t world,const uint32_t *cost) {
    const uint64_t room=meter_room_for(world,cost,meter_copies.biggest);
    if (room) {
        meter_copies.before=(*(const MeterBudget **)(uintptr_t)(world+0xad0+0x10))[4].used;
        meter_copies.made=1;
    }
    return room;
}
static ABI uint64_t meter_emitter_hook(uint64_t world,const uint32_t *cost) {
    const uint64_t emitter=(uint64_t)(uintptr_t)cost-0xec;
    const uint64_t *parts=*(const uint64_t **)(uintptr_t)(emitter+0xd8);
    uint32_t pieces=0;
    for (uint32_t i=0, n=*(const uint32_t *)(uintptr_t)(emitter+0xe0);parts && i<n;++i) {
        const uint64_t shape=parts[i] ? *(const uint64_t *)(uintptr_t)(parts[i]+0x48) : 0;
        const uint64_t hull=shape ? *(const uint64_t *)(uintptr_t)(shape+0x108) : 0;
        if (hull) pieces+=*(const uint32_t *)(uintptr_t)(hull+0x38);
    }
    const uint64_t room=meter_room_for(world,cost,pieces);
    meter_asked=room ? pieces : 0;
    return room;
}
static ABI uint64_t meter_emit_hook(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e) {
    meter_asked=0;
    const uint64_t copy=meter_emit(a,b,c,d,e);
    if (copy) meter_recent(meter_asked);
    return copy;
}
static void level_limits_install(void) {
    const char *percent=getenv("LBPPC_LEVEL_LIMITS"), *log=getenv("LBPPC_LEVEL_LIMITS_LOG");
    const char *flag=getenv("BB_ONLINE"), *npid=getenv("BB_SHADNET_NPID"), *user=getenv("LBPPC_NP_USER");
    const int online=(flag && flag[0]=='1') || (npid && *npid) || (user && *user); /* as BbSettings::FrameRateOnline */
    const int logged=log && (log[0]=='1' || log[0]=='2');
    const int from_env=percent && *percent;
    const long v=from_env ? strtol(percent,NULL,10) : lbp3gpu_create_limit();
    if (from_env || v!=100) {
        if (v<10 || v>800) fprintf(stderr,"LBPPC_LEVEL_LIMITS: 10 to 800 (percent), not applied\n");
        else if (online && v!=100) printf("Level limits: the game's own while online\n");
        else meter_percent=(unsigned)v;
    }
    if (meter_percent==100 && !logged) return;
    meter_init=(ABI void (*)(uint64_t,uint64_t))(uintptr_t)(image+METER_INIT);
    meter_update=(ABI void (*)(uint64_t,uint64_t,uint32_t,uint32_t))(uintptr_t)(image+METER_UPDATE);
    int ok=meter_hook_site(METER_INIT_SITE,METER_INIT,(void *)meter_init_hook);
    if (meter_percent>100) {
        static const uint64_t copies[]={0x3c20e,0x1b60a3,0x883859,0x883f2e};
        meter_room=(ABI uint64_t (*)(uint64_t,const uint32_t *))(uintptr_t)(image+0x194380);
        meter_emit=(ABI uint64_t (*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))(uintptr_t)(image+METER_EMIT);
        ok=ok && meter_hook_site(0x149580,0x194380,(void *)meter_emitter_hook) &&
           meter_hook_site(METER_EMIT_SITE,METER_EMIT,(void *)meter_emit_hook);
        for (size_t i=0;i<sizeof(copies)/sizeof(*copies);++i) ok=ok && meter_hook_site(copies[i],0x194380,(void *)meter_room_hook);
    }
    if (logged || meter_percent>100) ok=ok && meter_hook_site(METER_UPDATE_SITE,METER_UPDATE,(void *)meter_update_hook) &&
                   meter_hook_site(METER_UPDATE_SITE2,METER_UPDATE,(void *)meter_update_hook);
    printf("Level limits: %s\n",ok ? "ready" : "not changed (unexpected game code)");
}
/* lbppc: online co-op, the guest whose players stand still after a load (rexyness/LBPPC#18). Each game decodes the
 * host's frames of combined inputs as deltas from the frame before it (0x357890 against lockstep+0x2040): a key frame
 * starts over, a delta keeps each input's player id from the frame before. Frames that come while a game (re)loads are
 * skipped by their message handler (0xba7ba0 -> 0x3599d0), which keeps them as "the frame before" (0x3ae590) without
 * decoding them: no inputs, so no ids. If the next frame read is a delta, all its inputs get player id 0xffffffff,
 * match no controller (0x248a60) and are never applied: the world steps, its players never move. Skipped frames are
 * decoded first here, as the frame reader 0x3ae1d0 does, so the next delta finds the ids. */
enum { FRAME_SKIP_SITE=0x359a3f, FRAME_KEEP=0x3ae590, FRAME_DECODE=0x357890, LOCAL_USERS=0x33efd0, LOCAL_USER=0x33efe0,
       NET_GLOBALS=0x130d5b8 };
static ABI void (*frame_keep)(uint64_t,uint64_t);
static ABI void (*frame_decode)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
static ABI uint64_t (*local_users)(uint64_t,uint64_t);
static ABI uint64_t (*local_user)(uint64_t);
static ABI void frame_skip_hook(uint64_t lockstep,uint64_t frame) {
    const uint64_t user=local_user(local_users((uint64_t)(uintptr_t)(image+NET_GLOBALS),0));
    frame_decode(frame,0,1,(uint32_t)user,lockstep+0x2040);
    frame_keep(lockstep,frame);
}
static void frame_skip_install(void) {
    const char *online=getenv("BB_ONLINE");
    if (!online || online[0]!='1') return;
    unsigned char *s=near_image_alloc();
    if (!s) return;
    frame_keep=(ABI void (*)(uint64_t,uint64_t))(uintptr_t)(image+FRAME_KEEP);
    frame_decode=(ABI void (*)(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t))(uintptr_t)(image+FRAME_DECODE);
    local_users=(ABI uint64_t (*)(uint64_t,uint64_t))(uintptr_t)(image+LOCAL_USERS);
    local_user=(ABI uint64_t (*)(uint64_t))(uintptr_t)(image+LOCAL_USER);
    if (!net_hook_call(s,FRAME_SKIP_SITE,FRAME_KEEP,(void *)frame_skip_hook))
        printf("Online: frames skipped during a load are not decoded (unexpected game code)\n");
}
/* lbppc: online play runs both players' worlds in lockstep and compares them ("The game diverged"). rcpps and rsqrtps
 * are approximations whose results differ between CPU makers, harmless on a console where every machine is alike:
 * online, each site in the game and its spu.prx (exact_math_sites.inc, CUSA00473 1.28; checked first, else nothing
 * changes) jumps to a stub computing 1/x or 1/sqrt(x) exactly. dpps goes the same way, as a fixed sequence of additions.
 * LBPPC_EXACT_MATH=0 leaves them, =1 applies them offline too. */
static const struct { uint32_t offset; uint8_t site_length, moved, rip_at, rip_next; } exact_math_sites[]={
#include "exact_math_sites.inc"
};
/* A 3-byte VEX instruction on registers: map 1 (0F) or 3 (0F3A), prefix pp, 128 bits. */
static unsigned char *vex_op(unsigned char *o,unsigned map,unsigned pp,unsigned opcode,unsigned reg,unsigned first,unsigned rm) {
    *o++=0xc4;
    *o++=(unsigned char)((reg<8 ? 0x80 : 0)|0x40|(rm<8 ? 0x20 : 0)|map);
    *o++=(unsigned char)(((~first&15)<<3)|pp);
    *o++=(unsigned char)opcode;
    *o++=(unsigned char)(0xc0|((reg&7)<<3)|(rm&7));
    return o;
}
/* dpps as Intel documents it: (x0*y0+x1*y1)+(x2*y2+x3*y3), the elements not in the mask +0. */
static unsigned char *exact_dpps(unsigned char *o,const unsigned char *site) {
    const unsigned dst=((site[4]>>3)&7)|(site[1]&0x80 ? 0 : 8), rm=(site[4]&7)|(site[1]&0x20 ? 0 : 8);
    const unsigned first=(~(site[2]>>3))&15, mask=site[5];
    unsigned t=0, z;
    while (t==dst || t==first || t==rm) ++t;
    z=t+1;
    while (z==dst || z==first || z==rm) ++z;
    static const unsigned char below[]={0x48,0x8d,0xa4,0x24,0x40,0xff,0xff,0xff}; /* lea rsp,[rsp-192]: past the red zone */
    static const unsigned char above[]={0x48,0x8d,0xa4,0x24,0xc0,0x00,0x00,0x00}; /* lea rsp,[rsp+192] */
    memcpy(o,below,8); o+=8;
    *o++=0xc5; *o++=0xfc; *o++=0x11; *o++=(unsigned char)(0x04|(t<<3)); *o++=0x24;   /* vmovups [rsp],ymmT */
    *o++=0xc5; *o++=0xfc; *o++=0x11; *o++=(unsigned char)(0x44|(z<<3)); *o++=0x24; *o++=0x20; /* vmovups [rsp+32],ymmZ */
    o=vex_op(o,1,0,0x59,t,first,rm);                                                 /* vmulps t,first,rm */
    o=vex_op(o,1,0,0x57,z,z,z);                                                      /* vxorps z,z,z */
    o=vex_op(o,3,1,0x0c,t,z,t); *o++=(unsigned char)(mask>>4);                       /* vblendps t,z,t,mask>>4 */
    o=vex_op(o,1,3,0x7c,t,t,t);                                                      /* vhaddps t,t,t */
    o=vex_op(o,1,3,0x7c,t,t,t);                                                      /* vhaddps t,t,t */
    o=vex_op(o,1,0,0xc6,t,t,t); *o++=0;                                              /* vshufps t,t,t,0 */
    o=vex_op(o,3,1,0x0c,dst,z,t); *o++=(unsigned char)(mask&15);                     /* vblendps dst,z,t,mask&15 */
    *o++=0xc5; *o++=0xfc; *o++=0x10; *o++=(unsigned char)(0x44|(z<<3)); *o++=0x24; *o++=0x20; /* vmovups ymmZ,[rsp+32] */
    *o++=0xc5; *o++=0xfc; *o++=0x10; *o++=(unsigned char)(0x04|(t<<3)); *o++=0x24;   /* vmovups ymmT,[rsp] */
    memcpy(o,above,8); o+=8;
    return o;
}
static void exact_math_install(void) {
    const char *setting=getenv("LBPPC_EXACT_MATH"), *online=getenv("BB_ONLINE");
    if (setting ? setting[0]=='0' : !(online && online[0]=='1')) return;
    const size_t count=sizeof(exact_math_sites)/sizeof(*exact_math_sites);
    for (size_t i=0;i<count;++i) {
        const unsigned char *site=image+exact_math_sites[i].offset;
        const unsigned char op=site[0]==0xc5 ? site[2] : site[3];
        const int is_dpps=site[0]==0xc4 && (site[1]&0x1f)==3 && op==0x40 && (site[4]>>6)==3 && exact_math_sites[i].site_length==6;
        if ((site[0]!=0xc5 && site[0]!=0xc4) || (op!=0x52 && op!=0x53 && !is_dpps)) {
            fprintf(stderr,"Exact math: unexpected game code at 0x%x, not applied (online play may diverge)\n",exact_math_sites[i].offset);
            return;
        }
    }
    const float one=1.0f;
    unsigned char *stubs=NULL, *o=NULL;
    size_t chunks=0;
    for (size_t i=0;i<count;++i) {
        if (!stubs || (size_t)(o-stubs)+96>65536) {
            stubs=near_image_alloc();
            if (!stubs) { fprintf(stderr,"Exact math: no memory near the image after %zu sites (online play may diverge)\n",i); return; }
            memcpy(stubs,&one,4);
            o=stubs+16;
            ++chunks;
        }
        unsigned char *site=image+exact_math_sites[i].offset;
        const unsigned length=exact_math_sites[i].site_length, moved=exact_math_sites[i].moved;
        if (site[0]==0xc4 && (site[1]&0x1f)==3) {
            unsigned char *dot=o;
            o=exact_dpps(o,site);
            *o++=0xe9; { int32_t d=(int32_t)((site+moved)-(o+4)); memcpy(o,&d,4); o+=4; }
            const int32_t jump=(int32_t)(dot-(site+5));
            DWORD was;
            VirtualProtect(site,moved,PAGE_EXECUTE_READWRITE,&was);
            site[0]=0xe9; memcpy(site+1,&jump,4);
            for (unsigned k=5;k<moved;++k) site[k]=0x90;
            VirtualProtect(site,moved,was,&was);
            continue;
        }
        const unsigned rip_at=exact_math_sites[i].rip_at, rip_next=exact_math_sites[i].rip_next;
        const int vex2=site[0]==0xc5;
        const unsigned op_at=vex2 ? 2 : 3, modrm=site[op_at+1];
        const int is_sqrt=site[op_at]==0x52;
        const unsigned dst=((modrm>>3)&7)|(site[1]&0x80 ? 0 : 8);
        const unsigned src=(modrm>>6)==3 ? (unsigned)((modrm&7)|(!vex2 && !(site[1]&0x20) ? 8 : 0)) : 16;
        unsigned t=0;
        while (t==dst || t==src) ++t;
        unsigned char *stub=o;
        static const unsigned char below[]={0x48,0x8d,0xa4,0x24,0x60,0xff,0xff,0xff}; /* lea rsp,[rsp-160]: past the red zone */
        static const unsigned char above[]={0x48,0x8d,0xa4,0x24,0xa0,0x00,0x00,0x00}; /* lea rsp,[rsp+160] */
        memcpy(o,below,8); o+=8;
        *o++=0xc5; *o++=0xfc; *o++=0x11; *o++=(unsigned char)(0x04|(t<<3)); *o++=0x24;   /* vmovups [rsp],ymmT */
        *o++=0xc4; *o++=0xe2; *o++=0x79; *o++=0x18; *o++=(unsigned char)(0x05|(t<<3));   /* vbroadcastss xmmT,[rip+one] */
        { int32_t d=(int32_t)(stubs-(o+4)); memcpy(o,&d,4); o+=4; }
        if (is_sqrt) {
            memcpy(o,site,length); o[op_at]=0x51; o+=length;                             /* vsqrtps dst,src */
            *o++=0xc4; *o++=(unsigned char)(0x41|(dst<8 ? 0xa0 : 0));                    /* vdivps dst,xmmT,dst */
            *o++=(unsigned char)((~t&15)<<3); *o++=0x5e; *o++=(unsigned char)(0xc0|((dst&7)<<3)|(dst&7));
        } else {
            /* The site itself as vdivps dst,xmmT,src: same operands, another opcode and first source. */
            memcpy(o,site,length);
            o[op_at]=0x5e;
            o[op_at-1]=(unsigned char)((o[op_at-1]&0x87)|((~t&15)<<3));
            if (rip_at && rip_at<length) {
                int32_t d;
                memcpy(&d,site+rip_at,4);
                d=(int32_t)((site+rip_next+d)-(o+rip_next));
                memcpy(o+rip_at,&d,4);
            }
            o+=length;
        }
        *o++=0xc5; *o++=0xfc; *o++=0x10; *o++=(unsigned char)(0x04|(t<<3)); *o++=0x24;   /* vmovups ymmT,[rsp] */
        memcpy(o,above,8); o+=8;
        if (moved>length) {
            memcpy(o,site+length,moved-length);
            if (rip_at>=length) {
                int32_t d;
                memcpy(&d,site+rip_at,4);
                d=(int32_t)((site+rip_next+d)-(o+rip_next-length));
                memcpy(o+rip_at-length,&d,4);
            }
            o+=moved-length;
        }
        *o++=0xe9; { int32_t d=(int32_t)((site+moved)-(o+4)); memcpy(o,&d,4); o+=4; }
        const int32_t rel=(int32_t)(stub-(site+5));
        DWORD old;
        VirtualProtect(site,moved,PAGE_EXECUTE_READWRITE,&old);
        site[0]=0xe9; memcpy(site+1,&rel,4);
        for (unsigned k=5;k<moved;++k) site[k]=0x90;
        VirtualProtect(site,moved,old,&old);
    }
    printf("Online: exact math at %zu sites, %zu blocks of stubs\n",count,chunks);
}
static void hooks_install(const char *spec) {
    if (!spec || !*spec) return;
    unsigned char *stubs=near_image_alloc();
    if (!stubs) { fprintf(stderr,"Hook: no memory near the image\n"); return; }
    unsigned char *o=stubs;
    for (const char *p=spec; *p;) {
        char *end;
        uint64_t offset=strtoull(p,&end,0);
        unsigned length=*end==':' ? (unsigned)strtoul(end+1,&end,0) : 0;
        p=*end==',' ? end+1 : end+strlen(end);
        if (length<5 || length>32) { fprintf(stderr,"Hook: %llx needs a length of 5-32\n",(unsigned long long)offset); continue; }
        unsigned char *site=image+offset, *s=o;
        /* Safe in the middle of a function too: below the red zone, the flags, every scratch register and
           xmm0-15 saved on an aligned stack, and back through a memory jump (no register touched). */
        static const unsigned char enter[]={
            0x48,0x8d,0x64,0x24,0x80,                   /* lea rsp,[rsp-128]: past the red zone */
            0x55, 0x48,0x89,0xe5, 0x9c,                 /* push rbp; mov rbp,rsp; pushfq */
            0x50,0x51,0x52,0x56,0x57,0x41,0x50,0x41,0x51,0x41,0x52,0x41,0x53, /* rax rcx rdx rsi rdi r8-r11 */
            0x53,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,                     /* rbx r12-r15 */
            0x48,0x83,0xe4,0xf0, 0x48,0x81,0xec,0x00,0x01,0x00,0x00};          /* and rsp,-16; sub rsp,256 */
        memcpy(o,enter,sizeof(enter)); o+=sizeof(enter);
        for (int x=0;x<16;++x) {                                /* movups [rsp+16x],xmmx */
            if (x>=8) *o++=0x44;
            *o++=0x0f; *o++=0x11; *o++=(unsigned char)(0x84|((x&7)<<3)); *o++=0x24;
            int32_t disp=16*x; memcpy(o,&disp,4); o+=4;
        }
        *o++=0x49; *o++=0x89; *o++=0xe9;                       /* mov r9,rbp: the saved registers */
        *o++=0x49; *o++=0x89; *o++=0xd0;                       /* mov r8,rdx: the third argument */
        *o++=0x48; *o++=0x8d; *o++=0x8d; { int32_t d=136; memcpy(o,&d,4); o+=4; } /* lea rcx,[rbp+136]: the site's rsp */
        *o++=0x48; *o++=0x89; *o++=0xf2;                       /* mov rdx,rsi */
        *o++=0x48; *o++=0x89; *o++=0xfe;                       /* mov rsi,rdi */
        *o++=0x48; *o++=0xbf; memcpy(o,&offset,8); o+=8;       /* mov rdi,offset */
        uintptr_t fn=(uintptr_t)hook_log;
        *o++=0x48; *o++=0xb8; memcpy(o,&fn,8); o+=8;           /* mov rax,hook_log */
        *o++=0xff; *o++=0xd0;                                  /* call rax */
        for (int x=0;x<16;++x) {                                /* movups xmmx,[rsp+16x] */
            if (x>=8) *o++=0x44;
            *o++=0x0f; *o++=0x10; *o++=(unsigned char)(0x84|((x&7)<<3)); *o++=0x24;
            int32_t disp=16*x; memcpy(o,&disp,4); o+=4;
        }
        static const unsigned char leave[]={
            0x48,0x8d,0x65,0x88,                                /* lea rsp,[rbp-120] */
            0x41,0x5f,0x41,0x5e,0x41,0x5d,0x41,0x5c,0x5b,       /* r15-r12 rbx */
            0x41,0x5b,0x41,0x5a,0x41,0x59,0x41,0x58,0x5f,0x5e,0x5a,0x59,0x58, /* r11-r8 rdi rsi rdx rcx rax */
            0x9d, 0x5d,                                         /* popfq; pop rbp */
            0x48,0x8d,0xa4,0x24,0x80,0x00,0x00,0x00};            /* lea rsp,[rsp+128] */
        memcpy(o,leave,sizeof(leave)); o+=sizeof(leave);
        memcpy(o,site,length); o+=length;
        uintptr_t back=(uintptr_t)site+length;
        *o++=0xff; *o++=0x25; *o++=0; *o++=0; *o++=0; *o++=0;   /* jmp [rip+0] */
        memcpy(o,&back,8); o+=8;
        int32_t rel=(int32_t)((intptr_t)s-((intptr_t)site+5));
        DWORD old;
        VirtualProtect(site,length,PAGE_EXECUTE_READWRITE,&old);
        site[0]=0xe9; memcpy(site+1,&rel,4);
        for (unsigned i=5;i<length;++i) site[i]=0x90;
        VirtualProtect(site,length,old,&old);
        o=(unsigned char *)(((uintptr_t)o+15)&~(uintptr_t)15);
        fprintf(stderr,"Hook: guest 0x%llx hooked (%u bytes moved)\n",(unsigned long long)offset,length);
    }
}
#ifdef _WIN32 /* The thread and main-thread profilers: Windows thread names, module names and cycle counts. */
/* lbppc: performance diagnostics (LBPPC_PROFILE=1; the thread lines also online). The frame lines say a frame waited
 * for the game, not why: "Threads:" is the CPU each thread used every 5 seconds, from cycle counts (100% is one core),
 * and "Profile:" is where the game's main thread was during each slow frame's game time, sampled about 1000 times a
 * second. Every 30 seconds "Profile: slow frames" compares each place's share of slow frames with its share overall. */
typedef struct { DWORD tid; uint64_t cycles; } ThreadCycles;
static const char *thread_label(HANDLE thread,DWORD tid,char *out,size_t size) {
    extern const char *runtime_thread_name_of(unsigned long tid);
    const char *guest=runtime_thread_name_of(tid);
    if (guest && *guest) return guest;
    typedef HRESULT (WINAPI *Describe)(HANDLE,PWSTR *);
    static Describe describe;
    if (!describe) describe=(Describe)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    PWSTR wide=NULL;
    snprintf(out,size,"thread %lu",tid);
    if (describe && SUCCEEDED(describe(thread,&wide)) && wide) {
        if (*wide) WideCharToMultiByte(CP_UTF8,0,wide,-1,out,(int)size,NULL,NULL);
        LocalFree(wide);
    }
    return out;
}
static DWORD WINAPI thread_load_monitor(LPVOID arg) {
    (void)arg;
    enum { MAX_THREADS=512, SHOWN=14 };
    static ThreadCycles last[MAX_THREADS], next[MAX_THREADS];
    static struct { uint64_t used; char name[32]; } now[MAX_THREADS];
    size_t last_count=0;
    uint64_t last_tsc=0;
    const DWORD self=GetCurrentProcessId();
    const int wine=compat_wine_version()!=NULL;
    extern uint64_t runtime_tsc_frequency(void);
    const uint64_t tsc_hz=runtime_tsc_frequency();
    for (;;) {
        Sleep(5000);
        HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
        if (snapshot==INVALID_HANDLE_VALUE) continue;
        /* Thread cycles count at the time stamp counter's rate, so the counter's own advance is one core's worth. */
        const uint64_t tsc=__rdtsc(), elapsed=tsc-last_tsc;
        THREADENTRY32 entry;
        entry.dwSize=sizeof(entry);
        size_t count=0;
        uint64_t total=0;
        for (BOOL more=Thread32First(snapshot,&entry); more && count<MAX_THREADS; more=Thread32Next(snapshot,&entry)) {
            if (entry.th32OwnerProcessID!=self) continue;
            HANDLE thread=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ThreadID);
            if (!thread) continue;
            ULONG64 cycles=0;
            /* Wine/Proton has no thread cycle counts (every thread read 0%, #63): there the thread's CPU time,
             * in the counter's units. */
            if (!QueryThreadCycleTime(thread,&cycles) || (!cycles && wine)) {
                FILETIME created,ended,kernel,user;
                cycles=0;
                if (GetThreadTimes(thread,&created,&ended,&kernel,&user)) {
                    const uint64_t t100=(((uint64_t)kernel.dwHighDateTime<<32)|kernel.dwLowDateTime)+
                                        (((uint64_t)user.dwHighDateTime<<32)|user.dwLowDateTime);
                    cycles=(ULONG64)((double)t100*(double)tsc_hz/1.0e7);
                }
            }
            uint64_t before=cycles;
            for (size_t i=0;i<last_count;++i) if (last[i].tid==entry.th32ThreadID) { before=last[i].cycles; break; }
            next[count]=(ThreadCycles){entry.th32ThreadID,cycles};
            now[count].used=cycles-before;
            total+=now[count].used;
            char label[32];
            snprintf(now[count].name,sizeof(now[count].name),"%s",thread_label(thread,entry.th32ThreadID,label,sizeof(label)));
            CloseHandle(thread);
            ++count;
        }
        CloseHandle(snapshot);
        memcpy(last,next,count*sizeof(*last));
        const int first=last_tsc==0;
        last_count=count;
        last_tsc=tsc;
        if (first || !elapsed) continue;
        char line[1024];
        int n=snprintf(line,sizeof(line),"Threads: %.0f%% of one core over 5 s:",(double)total*100.0/(double)elapsed);
        for (int shown=0;shown<SHOWN;++shown) {
            size_t best=count;
            for (size_t i=0;i<count;++i) if (now[i].used && (best==count || now[i].used>now[best].used)) best=i;
            if (best==count || (double)now[best].used*100.0/(double)elapsed<1.0) break;
            n+=snprintf(line+n,sizeof(line)-(size_t)n,"%s %s %.0f%%",shown ? "," : "",now[best].name,(double)now[best].used*100.0/(double)elapsed);
            now[best].used=0;
        }
        puts(line);
    }
    return 0;
}
/* A place is the host module the main thread was in (or guest code), the nearest return address into the port's own
 * code (LBPPC-Game.exe, offset from its base: llvm-symbolizer names it) and the three nearest guest return addresses. */
typedef struct { int64_t qpc; uint64_t where; uint32_t port; uint32_t guest[3]; } ProfileSample;
typedef struct { uint64_t where; uint32_t port; uint32_t guest[3]; uint32_t slow, all; } ProfilePlace;
typedef struct { int64_t from, to; float frame_ms, game_ms; } SlowFrame;
enum { PROFILE_RING=32768, SLOW_FRAMES=64, GUEST_CODE=1 };
static ProfileSample profile_ring[PROFILE_RING];
static SlowFrame slow_frames[SLOW_FRAMES];
static volatile LONG slow_frames_written;
static int64_t profile_qpc_hz;
static DWORD profile_thread_id;
/* Called by the frame timing (vk_low_latency.cpp) on its own thread for each slow frame: the game's part of it ended
 * game_end_ago_ms before now. Only the timing thread writes, so publishing the count after the entry is enough. */
static void slow_frame_seen(double frame_ms,double game_start_ago_ms,double game_end_ago_ms) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const LONG at=slow_frames_written;
    SlowFrame *frame=&slow_frames[at%SLOW_FRAMES];
    frame->from=now.QuadPart-(int64_t)(game_start_ago_ms*(double)profile_qpc_hz/1000.0);
    frame->to=now.QuadPart-(int64_t)(game_end_ago_ms*(double)profile_qpc_hz/1000.0);
    frame->frame_ms=(float)frame_ms;
    frame->game_ms=(float)(game_start_ago_ms-game_end_ago_ms);
    InterlockedExchange(&slow_frames_written,at+1);
}
static int return_address(uint64_t value,uint64_t lo,uint64_t hi) {
    if (value<lo+8 || value>=hi) return 0;
    /* The image has unmapped gaps and this thread must not fault: the port treats that as a crash. */
    unsigned char before[7];
    SIZE_T read=0;
    if (!ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)(value-7),before,7,&read) || read!=7) return 0;
    return before[2]==0xe8 || before[5]==0xff || before[4]==0xff || before[1]==0xff || before[0]==0xff;
}
static const char *place_name(uint64_t where,char *out,size_t size) {
    snprintf(out,size,"?");
    if (where==GUEST_CODE) snprintf(out,size,"guest code");
    else if (where && !GetModuleBaseNameA(GetCurrentProcess(),(HMODULE)(uintptr_t)where,out,(DWORD)size)) snprintf(out,size,"?");
    return out;
}
static int same_place(const ProfileSample *s,const ProfilePlace *p) {
    return s->where==p->where && s->port==p->port && !memcmp(s->guest,p->guest,sizeof(p->guest));
}
static size_t place_of(ProfilePlace *places,size_t *used,size_t max,const ProfileSample *s) {
    size_t at=0;
    while (at<*used && !same_place(s,&places[at])) ++at;
    if (at==*used && *used<max) {
        places[at]=(ProfilePlace){s->where,s->port,{s->guest[0],s->guest[1],s->guest[2]},0,0};
        ++*used;
    }
    return at;
}
static DWORD WINAPI main_thread_profiler(LPVOID arg) {
    (void)arg;
    enum { MAX_PLACES=512, SHOWN=4, SUMMARY_SHOWN=10, STACK_WORDS=4096, SUMMARY_SECONDS=30 };
    static ProfilePlace frame_places[MAX_PLACES], summary[MAX_PLACES];
    static uint64_t words[STACK_WORDS];
    const uint64_t lo=(uint64_t)(uintptr_t)image, hi=lo+image_size_hint;
    MODULEINFO exe={0};
    GetModuleInformation(GetCurrentProcess(),GetModuleHandleA(NULL),&exe,sizeof(exe));
    const uint64_t port_lo=(uint64_t)(uintptr_t)exe.lpBaseOfDll, port_hi=port_lo+exe.SizeOfImage;
    HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,profile_thread_id);
    if (!thread) return 0;
    timeBeginPeriod(1);
    uint64_t written=0;
    LONG frames_done=0;
    size_t summary_used=0;
    uint32_t summary_frames=0;
    LARGE_INTEGER started;
    QueryPerformanceCounter(&started);
    int64_t next_summary=started.QuadPart+SUMMARY_SECONDS*profile_qpc_hz;
    for (;;) {
        Sleep(1);
        CONTEXT c;
        memset(&c,0,sizeof(c));
        c.ContextFlags=CONTEXT_CONTROL;
        size_t got=0;
        if (SuspendThread(thread)==(DWORD)-1) return 0;
        int have=GetThreadContext(thread,&c);
        if (have) {
            /* Only memory of the stack's own region: no allocation or lock while the thread is stopped. */
            MEMORY_BASIC_INFORMATION region;
            if (VirtualQuery((void *)(uintptr_t)c.Rsp,&region,sizeof(region))) {
                const uint64_t end=(uint64_t)(uintptr_t)region.BaseAddress+region.RegionSize;
                got=(size_t)((end-c.Rsp)/8);
                if (got>STACK_WORDS) got=STACK_WORDS;
                SIZE_T read=0;
                if (!ReadProcessMemory(GetCurrentProcess(),(const void *)(uintptr_t)c.Rsp,words,got*8,&read)) read=0;
                got=(size_t)read/8;
            }
        }
        ResumeThread(thread);
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (have) {
            ProfileSample *sample=&profile_ring[written%PROFILE_RING];
            memset(sample,0,sizeof(*sample));
            sample->qpc=now.QuadPart;
            if (c.Rip>=lo && c.Rip<hi) sample->where=GUEST_CODE;
            else {
                HMODULE module=NULL;
                GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(const char *)(uintptr_t)c.Rip,&module);
                sample->where=(uint64_t)(uintptr_t)module;
            }
            int found=0;
            for (size_t i=0;i<got && found<3;++i) {
                if (return_address(words[i],lo,hi)) sample->guest[found++]=(uint32_t)(words[i]-lo);
                else if (!found && !sample->port && return_address(words[i],port_lo,port_hi)) sample->port=(uint32_t)(words[i]-port_lo);
            }
            ++written;
        }
        /* Each slow frame whose game time has passed: its samples, newest first, while the ring still holds them. */
        const LONG frames_written=slow_frames_written;
        if (frames_written-frames_done>SLOW_FRAMES) frames_done=frames_written-SLOW_FRAMES;
        while (frames_done<frames_written && slow_frames[frames_done%SLOW_FRAMES].to<now.QuadPart) {
            const SlowFrame frame=slow_frames[frames_done%SLOW_FRAMES];
            ++frames_done;
            size_t used=0;
            uint32_t samples=0;
            for (uint64_t i=written; i>0 && written-i<PROFILE_RING; --i) {
                const ProfileSample *s=&profile_ring[(i-1)%PROFILE_RING];
                if (s->qpc<frame.from) break;
                if (s->qpc>frame.to) continue;
                const size_t at=place_of(frame_places,&used,MAX_PLACES,s);
                if (at<used) ++frame_places[at].slow;
                const size_t total_at=place_of(summary,&summary_used,MAX_PLACES,s);
                if (total_at<summary_used) ++summary[total_at].slow;
                ++samples;
            }
            ++summary_frames;
            char line[1024];
            int n=snprintf(line,sizeof(line),"Profile: slow frame %.1f ms, game %.1f ms, %u samples:",frame.frame_ms,frame.game_ms,samples);
            for (int shown=0;shown<SHOWN && n<(int)sizeof(line)-160;++shown) {
                size_t best=used;
                for (size_t i=0;i<used;++i) if (frame_places[i].slow && (best==used || frame_places[i].slow>frame_places[best].slow)) best=i;
                if (best==used) break;
                char name[64];
                n+=snprintf(line+n,sizeof(line)-(size_t)n,"%s %u%% %s < port 0x%x < 0x%x < 0x%x < 0x%x",shown ? "," : "",
                            frame_places[best].slow*100/(samples ? samples : 1),place_name(frame_places[best].where,name,sizeof(name)),
                            frame_places[best].port,frame_places[best].guest[0],frame_places[best].guest[1],frame_places[best].guest[2]);
                frame_places[best].slow=0;
            }
            puts(line);
        }
        if (now.QuadPart<next_summary) continue;
        next_summary+=SUMMARY_SECONDS*profile_qpc_hz;
        if (!summary_frames) continue;
        /* The same places' share of every sample over the period, so a place common in slow frames but no more common
         * than usual stands out as not the cause. */
        uint32_t slow_total=0, all_total=0;
        for (size_t i=0;i<summary_used;++i) slow_total+=summary[i].slow;
        for (uint64_t i=written; i>0 && written-i<PROFILE_RING; --i) {
            const ProfileSample *s=&profile_ring[(i-1)%PROFILE_RING];
            if (s->qpc<now.QuadPart-SUMMARY_SECONDS*profile_qpc_hz) break;
            ++all_total;
            for (size_t p=0;p<summary_used;++p) if (same_place(s,&summary[p])) { ++summary[p].all; break; }
        }
        printf("Profile: slow frames over %d s: %u frames, %u samples in their game time, %u samples in all\n",
               SUMMARY_SECONDS,summary_frames,slow_total,all_total);
        for (int shown=0;shown<SUMMARY_SHOWN;++shown) {
            size_t best=summary_used;
            for (size_t i=0;i<summary_used;++i) if (summary[i].slow && (best==summary_used || summary[i].slow>summary[best].slow)) best=i;
            if (best==summary_used) break;
            char name[64];
            printf("Profile:  %5.1f%% of slow, %5.1f%% of all: %s < port 0x%x < 0x%x < 0x%x < 0x%x\n",
                   summary[best].slow*100.0/(slow_total ? slow_total : 1),summary[best].all*100.0/(all_total ? all_total : 1),
                   place_name(summary[best].where,name,sizeof(name)),summary[best].port,summary[best].guest[0],summary[best].guest[1],summary[best].guest[2]);
            summary[best].slow=0;
        }
        summary_used=0;
        summary_frames=0;
    }
}
#endif
static void sync_log_install(void) {
    const char *online=getenv("BB_ONLINE");
#ifdef _WIN32
    const char *profile=getenv("LBPPC_PROFILE");
    const int profiling=profile && profile[0]=='1';
    if (profiling || (online && online[0]=='1')) CloseHandle(CreateThread(NULL,0,thread_load_monitor,NULL,0,NULL));
    if (profiling) {
        extern void (*lbppc_slow_frame_hook)(double,double,double);
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        profile_qpc_hz=hz.QuadPart;
        profile_thread_id=GetCurrentThreadId();
        lbppc_slow_frame_hook=slow_frame_seen;
        CloseHandle(CreateThread(NULL,0,main_thread_profiler,NULL,0,NULL));
    }
#endif
    const char *sort_fix=getenv("LBPPC_SORT_KEYS_FIX");
    if (sort_fix && sort_fix[0]=='1') {
        static const unsigned char site[]={0x4c,0x89,0xf7,0x4c,0x89,0xfe,0x44,0x89,0xe1};
        if (memcmp(image+SORT_KEYS_SITE,site,sizeof(site))) fprintf(stderr,"Sort: unexpected game code, not applied\n");
        else hooks_install("0x16c9475:9");
    }
    const char *shape_spec=getenv("LBPPC_SHAPE_FIX");
    if (shape_spec && shape_spec[0]=='1') {
        static const unsigned char shape[]={0xc5,0xfa,0x10,0x40,0x18};
        if (memcmp(image+SHAPE_SITE,shape,sizeof(shape))) fprintf(stderr,"Shape: unexpected game code, not applied\n");
        else hooks_install("0x16ca145:5");
    }
    const char *positions=getenv("LBPPC_POS_LOG");
    static const unsigned char update[]={0x55,0x48,0x89,0xe5,0x41,0x57};
    if (positions && positions[0]=='1') {
        if (memcmp(image+WORLD_UPDATE,update,sizeof(update))) fprintf(stderr,"Pos: unexpected game code, not logged\n");
        else hooks_install("0x254450:6");
    }
    if (!online || online[0]!='1') return;
    static const unsigned char send[]={0x41,0x8b,0x87,0x60,0x05,0x00,0x00}, receive[]={0x41,0x8b,0x47,0x34,0x85,0xc0};
    if (memcmp(image+SYNC_SEND_SITE,send,7) || memcmp(image+SYNC_RECEIVE_SITE,receive,6)) { fprintf(stderr,"Sync: unexpected game code, not logged\n"); return; }
    hooks_install("0x256d9a:7,0x269ed6:6");
}
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    fflush(NULL);
    _exit(20); /* no destructors: GPU, audio and guest threads are still running */
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
/* The game is built for the PS4's AMD Jaguar CPU: AVX throughout, and BMI1 (andn, bextr, blsi, blsr,
 * tzcnt), MOVBE, LZCNT and POPCNT in thousands of places, its libc's string functions among them.
 * Without them it stopped at the first one with an illegal instruction (0xc000001d in libc.prx
 * while module 0 initialized), except LZCNT, which older Intel CPUs run as BSR (other results).
 * Exit code 24 with a message instead; BB_SKIP_CPU_CHECK=1 starts anyway. The Legacy CPU profile
 * (scripts/cpu_compat.py; run.py sets BB_CPU_COMPAT=1) translates BMI1, LZCNT and MOVBE in the
 * linked image, so only the others stop the game then. */
static void check_cpu(void) {
    if (getenv("BB_SKIP_CPU_CHECK")) return;
    const int translated=getenv("BB_CPU_COMPAT")!=NULL;
    unsigned a=0, b=0, c=0, d=0, basic=0, leaf7=0, extended=0;
    if (__get_cpuid(1,&a,&b,&c,&d)) basic=c;
    if (__get_cpuid_max(0,NULL)>=7) { __cpuid_count(7,0,a,b,c,d); leaf7=b; }
    if (__get_cpuid(0x80000001,&a,&b,&c,&d)) extended=c;
    int avx=0;
    if (((basic>>27)&1) && ((basic>>28)&1)) { /* OSXSAVE and AVX: the OS also has to save YMM state */
        unsigned low, high;
        __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
        avx=(low&6)==6;
    }
    const struct { int present, translatable; const char *name; } features[]={
        {avx,0,"AVX"}, {(leaf7>>3)&1,1,"BMI1"}, {(basic>>22)&1,1,"MOVBE"}, {(extended>>5)&1,1,"LZCNT"},
        {(basic>>23)&1,0,"POPCNT"}, {(basic>>20)&1,0,"SSE4.2"},
    };
    char missing[64]="", translations[64]="";
    for (size_t i=0;i<sizeof(features)/sizeof(*features);++i) {
        if (features[i].present) continue;
        char *list=translated && features[i].translatable ? translations : missing;
        if (*list) strcat(list,", ");
        strcat(list,features[i].name);
    }
    if (*translations) printf("CPU: no %s; the Legacy CPU translations run instead (best effort)\n",translations);
    if (!*missing) return;
    unsigned words[12]={0};
    char brand[49]="";
    if (__get_cpuid_max(0x80000000,NULL)>=0x80000004)
        for (unsigned i=0;i<3;++i) __get_cpuid(0x80000002+i,&words[i*4],&words[i*4+1],&words[i*4+2],&words[i*4+3]);
    memcpy(brand,words,48);
    for (size_t n=strlen(brand); n && brand[n-1]==' '; --n) brand[n-1]=0;
    const char *name=brand;
    while (*name==' ') ++name;
    if (!*name) name="unknown processor";
    fprintf(stderr,"STOP: unsupported CPU %s: missing %s (needs Intel Core 4th generation or newer, or AMD Ryzen)\n",name,missing);
#ifdef _WIN32
    char text[512];
    snprintf(text,sizeof(text),"This processor cannot run the game:\n%s\n\nMissing instructions: %s\n\n"
             "The game uses instructions of the PS4's processor. They need an Intel Core of the 4th "
             "generation (Haswell, 2013) or newer, or an AMD Ryzen.",name,missing);
    MessageBoxA(NULL,text,"LBPPC",MB_OK|MB_ICONERROR|MB_SETFOREGROUND);
#endif
    exit(24);
}
#ifdef _WIN32
static void describe_address(char *out, size_t size, uintptr_t address) {
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    if (image && address-(uintptr_t)image<0x20000000) { snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image); return; }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
    snprintf(out,size,"%p",(void *)address);
}
static int fatal_reported;
static LONG fatal_exception(EXCEPTION_POINTERS *info) {
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) { Sleep(INFINITE); }
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2)
        fprintf(stderr,"Fault: %s access to %p at %s (thread %lu)\n",
                record->ExceptionInformation[0]==1 ? "write" : record->ExceptionInformation[0]==8 ? "execute" : "read",
                (void *)record->ExceptionInformation[1],where,GetCurrentThreadId());
    else
        fprintf(stderr,"Fault: exception 0x%08lx at %s (thread %lu)\n",record->ExceptionCode,where,GetCurrentThreadId());
    /* Windows reports a non-canonical address (bits 48-63 not a copy of bit 47: a general protection fault) as
     * ffffffffffffffff. That is not a -1 handle: the pointer the instruction used is in the registers below
     * (tickets #122, #137: float data read as a pointer). */
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2 && record->ExceptionInformation[1]==~(ULONG_PTR)0)
        fprintf(stderr,"  (address ffffffffffffffff = a non-canonical pointer, not -1: see the instruction's base register below)\n");
    {
        char line[256];
        if (runtime_lbp3_fault_context(line,sizeof(line))>0) fprintf(stderr,"  %s\n",line);
    }
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    fprintf(stderr,"  r8=%016llx  r9=%016llx  r10=%016llx r11=%016llx\n  r12=%016llx r13=%016llx r14=%016llx r15=%016llx\n",
            c->R8,c->R9,c->R10,c->R11,c->R12,c->R13,c->R14,c->R15);
    {
        typedef HRESULT (WINAPI *GetDescription)(HANDLE,PWSTR *);
        GetDescription get=(GetDescription)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
        PWSTR wide=NULL;
        char name[96]="";
        if (get && SUCCEEDED(get(GetCurrentThread(),&wide)) && wide) {
            WideCharToMultiByte(CP_UTF8,0,wide,-1,name,sizeof(name),NULL,NULL);
            LocalFree(wide);
        }
        fprintf(stderr,"  thread name '%s'\n",name);
    }
    {   /* lbppc diagnostics: physical aliases of the registers' targets */
        extern void runtime_memory_report_aliases(uintptr_t address);
        const CONTEXT *c=info->ContextRecord;
        const DWORD64 regs[]={c->Rbx,c->Rsi,c->Rdi,c->R11,c->R14};
        for (int i=0; i<5; ++i) if (regs[i]>=0x1000000000ull && regs[i]<0xfc00000000ull) runtime_memory_report_aliases((uintptr_t)regs[i]);
    }
    {   /* lbppc: the first 0x40 bytes of every guest object a register points to. Word 0 is the object's vtable when it
         * has one (shown as a guest offset): it names the class whose field held the bad pointer, and a freed object
         * shows as allocator words or data where the class's pointers should be (tickets #122, #137, #147). */
        static const char *const names[]={"rax","rbx","rcx","rdx","rsi","rdi","rbp","r8","r9","r10","r11","r12","r13","r14","r15"};
        const DWORD64 regs[]={c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->R8,c->R9,c->R10,c->R11,c->R12,c->R13,c->R14,c->R15};
        for (int i=0; i<15; ++i) {
            const uintptr_t at=(uintptr_t)regs[i]&~(uintptr_t)7;
            if (at<0x1000000000ull || at>=0xfc00000000ull) continue;
            int seen=0;
            for (int j=0; j<i; ++j) if (((uintptr_t)regs[j]&~(uintptr_t)7)==at) seen=1;
            if (seen) continue;
            uint64_t words[8];
            SIZE_T got=0;
            if (!ReadProcessMemory(GetCurrentProcess(),(void *)at,words,sizeof(words),&got) || got!=sizeof(words)) continue;
            char first[MAX_PATH+64]="";
            if (image && words[0]-(uintptr_t)image<0x20000000) describe_address(first,sizeof(first),(uintptr_t)words[0]);
            fprintf(stderr,"  [%s] %016llx: %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx%s%s\n",names[i],
                    (unsigned long long)at,(unsigned long long)words[0],(unsigned long long)words[1],(unsigned long long)words[2],
                    (unsigned long long)words[3],(unsigned long long)words[4],(unsigned long long)words[5],(unsigned long long)words[6],
                    (unsigned long long)words[7],first[0] ? " word 0 = " : "",first);
        }
        /* lbppc: FREERING (runtime_lbp3_60fps.c): a register into a block the game freed lately = use after free (tickets #122, #137) */
        int any_freed=0, ring_on=0;
        for (int i=0; i<15; ++i) {
            const uintptr_t at=(uintptr_t)regs[i];
            if (at<0x1000000000ull || at>=0xfc00000000ull) continue;
            int seen=0;
            for (int j=0; j<i; ++j) if ((uintptr_t)regs[j]==at) seen=1;
            if (seen) continue;
            char line[512];
            const int got=runtime_lbp3_free_lookup(at,line,sizeof(line));
            if (got>=0) ring_on=1;
            if (got>0) { fprintf(stderr,"  [%s] %s\n",names[i],line); any_freed=1; }
        }
        if (ring_on && !any_freed) fprintf(stderr,"  FREERING: no register points into a block among the game's last frees\n");
    }
    if (gpu_enabled) bbgpu_dump_guest_writes(info);
    if (gpu_enabled) bbgpu_report_compiles(); /* a crash in the driver's shader compiler (igc64.dll) */
    /* Return addresses near the top of the stack: system libraries (the C runtime's memcpy)
     * keep no frame pointers, so the rbp chain below can skip their caller. */
    for (int slot=0, shown=0; slot<64 && shown<6; ++slot) {
        uintptr_t value=0;
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(c->Rsp+slot*8),&value,sizeof(value),&got) || got!=sizeof(value)) break;
        HMODULE owner=NULL;
        int code_ref=(image && value-(uintptr_t)image<0x20000000) ||
                     (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)value,&owner) && owner==GetModuleHandleA(NULL));
        if (!code_ref) continue;
        describe_address(where,sizeof(where),value);
        fprintf(stderr,"  [rsp+0x%x] %s\n",slot*8,where);
        ++shown;
    }
    /* lbppc: the host call chain by the modules' unwind data: driver code (nvoglv64.dll) uses rbp for data, so the
     * rbp chain below stops at once, and its frames are too deep for the scan above. Host code only: guest code
     * has no unwind data. */
    if (!(image && (uintptr_t)c->Rip-(uintptr_t)image<0x20000000)) {
        CONTEXT unwind=*c;
        for (int depth=0; depth<20 && unwind.Rip; ++depth) {
            DWORD64 base=0;
            PRUNTIME_FUNCTION function=RtlLookupFunctionEntry(unwind.Rip,&base,NULL);
            if (function) {
                PVOID handler_data=NULL;
                DWORD64 establisher=0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,unwind.Rip,function,&unwind,&handler_data,&establisher,NULL);
            } else { /* a leaf function: the return address is on top of the stack */
                uintptr_t value=0;
                SIZE_T got=0;
                if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)unwind.Rsp,&value,sizeof(value),&got) || got!=sizeof(value)) break;
                unwind.Rip=value;
                unwind.Rsp+=8;
            }
            if (!unwind.Rip || (image && (uintptr_t)unwind.Rip-(uintptr_t)image<0x20000000)) break;
            describe_address(where,sizeof(where),(uintptr_t)unwind.Rip);
            fprintf(stderr,"  unwind #%d %s\n",depth,where);
        }
    }
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        rbp=frame[0];
    }
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(),3);
    return EXCEPTION_CONTINUE_SEARCH;
}
/* --timeout seconds: where every thread is (name, instruction, return addresses on its stack), then exit 4.
 * For a game that hangs instead of stopping. */
static DWORD WINAPI watchdog_thread(LPVOID arg) {
    Sleep((DWORD)(uintptr_t)arg*1000);
    typedef HRESULT (WINAPI *GetDescription)(HANDLE,PWSTR *);
    GetDescription describe=(GetDescription)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),"GetThreadDescription");
    fprintf(stderr,"Watchdog: %lu s passed; threads:\n",(unsigned long)(uintptr_t)arg);
    HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    THREADENTRY32 entry={.dwSize=sizeof(entry)};
    for (BOOL more=Thread32First(snapshot,&entry); more; more=Thread32Next(snapshot,&entry)) {
        if (entry.th32OwnerProcessID!=GetCurrentProcessId() || entry.th32ThreadID==GetCurrentThreadId()) continue;
        HANDLE thread=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ThreadID);
        if (!thread) continue;
        char name[96]="";
        PWSTR wide=NULL;
        if (describe && SUCCEEDED(describe(thread,&wide)) && wide) {
            WideCharToMultiByte(CP_UTF8,0,wide,-1,name,sizeof(name),NULL,NULL);
            LocalFree(wide);
        }
        /* Copy the registers and the top of the stack, then let the thread go at once: a suspended thread
           can hold a lock that printing needs (stdio's, the loader's). */
        CONTEXT c={.ContextFlags=CONTEXT_FULL};
        static uintptr_t stack[512];
        size_t words=0;
        int captured=0;
        if (SuspendThread(thread)!=(DWORD)-1) {
            captured=GetThreadContext(thread,&c);
            for (; captured && words<512; ++words) {
                SIZE_T got=0;
                if (!ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)(c.Rsp+words*8),&stack[words],8,&got) || got!=8) break;
            }
            ResumeThread(thread);
        }
        if (captured) {
            char where[MAX_PATH+64];
            describe_address(where,sizeof(where),(uintptr_t)c.Rip);
            fprintf(stderr,"  thread %lu '%s' at %s\n",entry.th32ThreadID,name,where);
            for (size_t slot=0, shown=0; slot<words && shown<8; ++slot) {
                uintptr_t value=stack[slot];
                HMODULE owner=NULL;
                int code_ref=(image && value-(uintptr_t)image<0x20000000) ||
                             (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)value,&owner) && owner==GetModuleHandleA(NULL));
                if (!code_ref) continue;
                describe_address(where,sizeof(where),value);
                fprintf(stderr,"    [rsp+0x%zx] %s\n",slot*8,where);
                ++shown;
            }
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(),4);
    return 0;
}
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    /* lbppc diagnostics (#43): lbppc_read_trap_set's range: the first access after each arming is named. */
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2 && read_trap_hi &&
        record->ExceptionInformation[1]>=read_trap_lo && record->ExceptionInformation[1]<read_trap_hi) {
        DWORD old;
        /* LBPPC_TRAP_RANGE over GPU-written memory: the GPU tracker sees the access first (it copies the GPU's
           data back), so the trap does not hide it from the game or from the means below. */
        if (gpu_enabled && getenv("LBPPC_TRAP_RANGE")) bbgpu_handle_fault(info,(void *)record->ExceptionInformation[1]);
        VirtualProtect((void *)read_trap_lo,(SIZE_T)(read_trap_hi-read_trap_lo),PAGE_READWRITE,&old);
        if (read_trap_exact()) {
            const uintptr_t at=(uintptr_t)record->ExceptionInformation[1], rip=(uintptr_t)info->ContextRecord->Rip;
            /* LBPPC_TRAP_SITES=n (A7): name up to n distinct instructions (default 16, at most 128). */
            static uintptr_t sites[128]; static LONG nsites, inside, outside, max_sites=-1;
            if (max_sites<0) {
                const long n=getenv("LBPPC_TRAP_SITES") ? strtol(getenv("LBPPC_TRAP_SITES"),NULL,0) : 16;
                max_sites=n<1 ? 16 : n>128 ? 128 : n;
            }
            const int in=at>=read_trap_exact_lo && at<read_trap_exact_hi;
            InterlockedIncrement(in ? &inside : &outside);
            if (in) {
                LONG i=0;
                while (i<nsites && sites[i]!=rip) ++i;
                if (i==nsites && i<max_sites) {
                    sites[i]=rip; nsites=i+1;
                    char line[600], where[MAX_PATH+64];
                    describe_address(where,sizeof(where),rip);
                    int len=snprintf(line,sizeof(line),"Read trap exact: %s at +%#llx of the range by %s "
                                     "(thread %lu)",record->ExceptionInformation[0] ? "write" : "read",
                                     (unsigned long long)(at-read_trap_exact_lo),where,GetCurrentThreadId());
                    /* The first image addresses on the stack (the guest code that led here). */
                    const uint64_t *sp=(const uint64_t *)(uintptr_t)info->ContextRecord->Rsp;
                    for (int k=0,found=0; k<256 && found<6 && len>0 && len<(int)sizeof(line)-24; ++k) {
                        uint64_t v; SIZE_T got;
                        if (!ReadProcessMemory(GetCurrentProcess(),sp+k,&v,8,&got)) break;
                        if (image && v-(uintptr_t)image<image_size_hint) {
                            len+=snprintf(line+len,sizeof(line)-len," g%llx",(unsigned long long)(v-(uintptr_t)image));
                            ++found;
                        }
                    }
                    if (len>0 && len<(int)sizeof(line)-1) line[len++]='\n';
                    DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)len,&w,NULL);
                }
            }
            /* The first texel's read: the reader's registers (#43: spu.prx's decode loop keeps the scale in xmm1
               and writes x, y, z floats to rsi, rdi, rbx; a zero texel leaves them as they were). */
            static LONG firsts;
            if (at==read_trap_exact_lo && InterlockedIncrement(&firsts)<=400) {
                const CONTEXT *x=info->ContextRecord;
                float scale; memcpy(&scale,&x->Xmm1,4);
                /* The three grids are a staggered velocity grid: x 65x32x16 (row 0x104, slice 0x2080 bytes),
                   y 64x33x16 (row 0x100, slice 0x2100), z 64x32x17 (row 0x100, slice 0x2000). Mean and mean
                   absolute value of each whole grid as it is before this decode. */
                const DWORD64 outs[3]={x->Rsi,x->Rdi,x->Rbx};
                const int dims[3][3]={{65,32,16},{64,33,16},{64,32,17}};
                double mean[3]={0}, mabs[3]={0};
                for (int o=0;o<3;++o) {
                    const int w=dims[o][0], h=dims[o][1], d=dims[o][2];
                    if (IsBadReadPtr((void *)outs[o],(UINT_PTR)w*h*d*4)) continue;
                    const float *g=(const float *)outs[o];
                    double s=0, a=0;
                    for (int k=0;k<w*h*d;++k) { s+=g[k]; a+=fabs(g[k]); }
                    mean[o]=s/(w*h*d); mabs[o]=a/(w*h*d);
                }
                fprintf(stderr,"Wind grid: decode +%#llx scale %g, grids %#llx: mean %.5f %.5f %.5f, mean abs %.5f %.5f %.5f\n",
                        (unsigned long long)(rip-(uintptr_t)image),(double)scale,(unsigned long long)x->Rsi,
                        mean[0],mean[1],mean[2],mabs[0],mabs[1],mabs[2]);
            }
            /* LBPPC_TRAP_RANGE: each access to the range's first float, the mean and mean absolute value of the
               whole range as floats (before a write lands), and who made it. */
            static LONG range_means;
            if (at==read_trap_exact_lo && getenv("LBPPC_TRAP_RANGE") && InterlockedIncrement(&range_means)<=300) {
                const float *g=(const float *)read_trap_exact_lo;
                const size_t n=(size_t)(read_trap_exact_hi-read_trap_exact_lo)/4;
                double s=0, a=0;
                for (size_t k=0;k<n;++k) { s+=g[k]; a+=fabs(g[k]); }
                char where[MAX_PATH+64];
                describe_address(where,sizeof(where),rip);
                fprintf(stderr,"Trap range mean: %s by %s: mean %.5f, mean abs %.5f, first %g\n",
                        record->ExceptionInformation[0] ? "write" : "read",where,s/(double)n,a/(double)n,(double)g[0]);
            }
            const LONG f=InterlockedIncrement(&read_trap_faults);
            if (f%2000==0) fprintf(stderr,"Read trap exact: %ld accesses inside, %ld outside so far\n",inside,outside);
            /* Let this one access through, then close the pages again (single step). 200000 faults per arming. */
            if (f<200000) { info->ContextRecord->EFlags|=0x100; read_trap_rearm=1; }
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        const LONG n=InterlockedIncrement(&read_trap_hits);
        if (n<=24 || n%300==0) {
            char line[400], where[MAX_PATH+64];
            describe_address(where,sizeof(where),(uintptr_t)info->ContextRecord->Rip);
            const int len=snprintf(line,sizeof(line),"Read trap #%ld: %s at +%#llx by %s (thread %lu)\n",n,
                                   record->ExceptionInformation[0] ? "write" : "read",
                                   (unsigned long long)(record->ExceptionInformation[1]-read_trap_lo),where,
                                   GetCurrentThreadId());
            DWORD w; WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)len,&w,NULL);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code==EXCEPTION_SINGLE_STEP && read_trap_rearm) {
        read_trap_rearm=0;
        info->ContextRecord->EFlags&=~(DWORD)0x100;
        DWORD old;
        if (read_trap_hi)
            VirtualProtect((void *)read_trap_lo,(SIZE_T)(read_trap_hi-read_trap_lo),PAGE_NOACCESS,&old);
        if (!(info->ContextRecord->Dr6&15)) return EXCEPTION_CONTINUE_EXECUTION;
    }
    if ((code==STATUS_FLOAT_MULTIPLE_TRAPS || code==EXCEPTION_FLT_INVALID_OPERATION ||
         code==EXCEPTION_FLT_DIVIDE_BY_ZERO) && getenv("LBPPC_FPTRAP") && fptrap_report(info))
        return EXCEPTION_CONTINUE_EXECUTION;
    if (code==EXCEPTION_SINGLE_STEP && (info->ContextRecord->Dr6&15)) { /* BB_WATCH / BB_WATCH_ADDR: a write */
        /* BB_WATCH_MAX=n: hits printed (default 40). */
        static long watch_max=-1;
        if (watch_max<0) watch_max=getenv("BB_WATCH_MAX") ? strtol(getenv("BB_WATCH_MAX"),NULL,0) : 40;
        /* BB_WATCH_VALUE=u32: only writes leaving that value in either half of the watched 8 bytes. */
        int wanted=1;
        if (getenv("BB_WATCH_VALUE")) {
            static uint32_t want; static int want_read;
            if (!want_read) { want=(uint32_t)strtoul(getenv("BB_WATCH_VALUE"),NULL,0); want_read=1; }
            DWORD64 d6=info->ContextRecord->Dr6;
            DWORD64 s=d6&1 ? info->ContextRecord->Dr0 : d6&2 ? info->ContextRecord->Dr1 :
                      d6&4 ? info->ContextRecord->Dr2 : info->ContextRecord->Dr3;
            const uint32_t *h=(const uint32_t *)(uintptr_t)s;
            wanted=h[0]==want || h[1]==want;
        }
        if (wanted && InterlockedIncrement(&watch_hits)<=watch_max) {
            char line[1024], where[MAX_PATH+64], from[MAX_PATH+64];
            describe_address(where,sizeof(where),(uintptr_t)info->ContextRecord->Rip);
            DWORD64 dr6=info->ContextRecord->Dr6;
            DWORD64 slot=dr6&1 ? info->ContextRecord->Dr0 : dr6&2 ? info->ContextRecord->Dr1 :
                         dr6&4 ? info->ContextRecord->Dr2 : info->ContextRecord->Dr3;
            uint64_t value=*(uint64_t *)(uintptr_t)slot;
            uint64_t top=*(uint64_t *)(uintptr_t)info->ContextRecord->Rsp;
            describe_address(from,sizeof(from),(uintptr_t)top);
            const CONTEXT *cx=info->ContextRecord;
            int n=snprintf(line,sizeof(line),"WATCH write to %p before %s, value %016llx, [rsp] %s (thread %lu)"
                           " rsi %llx rdi %llx rcx %llx rdx %llx\n",
                           (void *)(uintptr_t)slot,where,(unsigned long long)value,from,GetCurrentThreadId(),
                           (unsigned long long)cx->Rsi,(unsigned long long)cx->Rdi,(unsigned long long)cx->Rcx,
                           (unsigned long long)cx->Rdx);
            /* The guest code that led here: the first image addresses on the stack (BB_WATCH_STACK=1). */
            if (getenv("BB_WATCH_STACK") && n>0 && n<(int)sizeof(line)) {
                --n;
                const uint64_t *sp=(const uint64_t *)(uintptr_t)cx->Rsp;
                int found=0;
                /* BB_WATCH_STACK=n above 6: that many (up to 24). */
                const int want=atoi(getenv("BB_WATCH_STACK"))>6 ? atoi(getenv("BB_WATCH_STACK")) : 6;
                /* The frame-pointer chain first (guest code keeps rbp frames): the real callers, not stale slots. */
                uint64_t fp=cx->Rbp;
                n+=snprintf(line+n,sizeof(line)-n," | rbp chain");
                for (int k=0; k<8 && n<(int)sizeof(line)-24; ++k) {
                    uint64_t pair[2]; SIZE_T got;
                    if (!fp || !ReadProcessMemory(GetCurrentProcess(),(void *)(uintptr_t)fp,pair,16,&got)) break;
                    if (!image || pair[1]-(uintptr_t)image>=image_size_hint) break;
                    n+=snprintf(line+n,sizeof(line)-n," g%llx",(unsigned long long)(pair[1]-(uintptr_t)image));
                    fp=pair[0];
                }
                n+=snprintf(line+n,sizeof(line)-n," | stack");
                for (int k=0; k<1024 && found<want && found<24; ++k) {
                    uint64_t v; SIZE_T got;
                    if (!ReadProcessMemory(GetCurrentProcess(),sp+k,&v,8,&got)) break;
                    if (image && v-(uintptr_t)image<image_size_hint && n<(int)sizeof(line)-24) {
                        n+=snprintf(line+n,sizeof(line)-n," g%llx",(unsigned long long)(v-(uintptr_t)image)); ++found;
                    }
                }
                if (n<(int)sizeof(line)-1) line[n++]='\n';
            }
            DWORD written;
            WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)n,&written,NULL);
        }
        info->ContextRecord->Dr6=0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* GPU page tracking (write-protected guest pages) is resolved first. */
        if (gpu_enabled && bbgpu_handle_fault(info,(void *)record->ExceptionInformation[1])) return EXCEPTION_CONTINUE_EXECUTION;
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in bb_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)bb_longjmp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        /* bbport: the C runtime handles none of its own faults (a bad pointer to memcpy or
         * free from the port or the game): reported with the call chain into them, instead of
         * Windows ending the process without a word (crashes after 1-2 hours in ucrtbase.dll). */
        if (!ours && module && (module==GetModuleHandleA("ucrtbase.dll") || module==GetModuleHandleA("msvcrt.dll") ||
                                module==GetModuleHandleA("vcruntime140.dll")))
            ours=1;
        if (ours) return fatal_exception(info);
        /* Not ours (a driver, SDL, Windows): its owner may handle it. The first few are noted with WriteFile
         * alone (no locks), since a process that then ends with no report died of one of them. */
        static volatile long noted;
        if (InterlockedIncrement(&noted)<=8) {
            char line[256], where[MAX_PATH+64];
            describe_address(where,sizeof(where),rip);
            int n=snprintf(line,sizeof(line),"Exception 0x%08lx in %s, address %p, rsp %p (thread %lu), passed on\n",
                           code,where,record->NumberParameters>=2 ? (void *)record->ExceptionInformation[1] : NULL,
                           (void *)(uintptr_t)info->ContextRecord->Rsp,GetCurrentThreadId());
            DWORD written;
            if (n>0) WriteFile(GetStdHandle(STD_ERROR_HANDLE),line,(DWORD)n,&written,NULL);
        }
        /* lbppc (#66/#53): an access violation in the driver's shader compiler (Intel igc64.dll on HD 620/630,
         * drivers 101.2140/101.2145) while it builds one pipeline: the build is abandoned at its recovery point
         * (gpu/shim/bbport_write_log.cpp) and that pipeline's draws are skipped, instead of ending the game. Only
         * igc64.dll, whose own code does not handle its faults; LBPPC_DRIVER_FAULT_GUARD=any also takes any other
         * module's fault during a build (tests), =0 turns the guard off (the build site does not set the point). */
        if (code==EXCEPTION_ACCESS_VIOLATION && runtime_driver_fault_recover && module) {
            static int any=-1;
            if (any<0) { const char *g=getenv("LBPPC_DRIVER_FAULT_GUARD"); any=g && !strcmp(g,"any"); }
            if (any || module==GetModuleHandleA("igc64.dll")) {
                static const char text[]="Driver compiler fault: the pipeline being built is left out (its draws are skipped)\n";
                DWORD written;
                WriteFile(GetStdHandle(STD_ERROR_HANDLE),text,(DWORD)(sizeof(text)-1),&written,NULL);
                unsigned long long *buffer=*runtime_driver_fault_recover;
                runtime_driver_fault_recover=NULL;
                compat_resume_at(info->ContextRecord,buffer);
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
    }
    /* BB_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info); }
/* Guest code reads its TCB with `mov rax, gs:[0]` (link_*.py rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    static const unsigned char load[]={0x65,0x48,0x8b,0x04,0x25,0,0,0,0};
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1) || segments[s].size<sizeof(load)) continue;
        unsigned char *at=image+segments[s].address, *end=at+segments[s].size-sizeof(load);
        for (; at<=end; ++at)
            if (at[0]==0x65 && !memcmp(at,load,sizeof(load))) { memcpy(at+5,&displacement,4); ++patched; at+=sizeof(load)-1; }
    }
    return patched;
}
#endif
#ifndef _WIN32
static void fault(int sig, siginfo_t *info, void *context) {
    /* GPU page tracking (write-protected guest pages) is resolved first. */
    if (gpu_enabled && sig == SIGSEGV && bbgpu_handle_fault(context, info->si_addr)) return;
    /* A speculative guest memory read (runtime_memory.c) failed: resume its recovery point. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* The process is terminating: dladdr/snprintf are acceptable here. */
    ucontext_t *uc = context;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    char line[512];
    Dl_info where;
    if (rip - (uintptr_t)image < 0x10000000)
        snprintf(line, sizeof(line), "Guest fault (signal %d) at guest offset 0x%lx, address %p\n",
                 sig, (unsigned long)(rip - (uintptr_t)image), info->si_addr);
    else if (dladdr((void *)rip, &where) && where.dli_fname)
        snprintf(line, sizeof(line), "Host fault (signal %d) in %s+0x%lx (%s), address %p\n", sig, where.dli_fname,
                 (unsigned long)(rip - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?", info->si_addr);
    else
        snprintf(line, sizeof(line), "Fault (signal %d) at RIP %p, address %p\n", sig, (void *)rip, info->si_addr);
    { ssize_t written_=write(2, line, strlen(line)); (void)written_; }
    if (gpu_enabled) bbgpu_dump_guest_writes(context);
    if (gpu_enabled) bbgpu_report_compiles();
    /* Host call chain (frames with unwind info; guest frames end it). */
    void *frames[32];
    int depth = backtrace(frames, 32);
    for (int i = 2; i < depth; ++i) {
        if (dladdr(frames[i], &where) && where.dli_fname)
            snprintf(line, sizeof(line), "  #%d %s+0x%lx (%s)\n", i, where.dli_fname,
                     (unsigned long)((uintptr_t)frames[i] - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?");
        else
            snprintf(line, sizeof(line), "  #%d %p\n", i, frames[i]);
        ssize_t written_=write(2, line, strlen(line)); (void)written_;
    }
    _exit(128 + sig);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) { (void)sig; (void)info; dump_frames(context); }
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    const char head[]="STOP: watchdog timeout; thread stacks:\n";
    { ssize_t written_=write(2,head,sizeof(head)-1); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    usleep(100000);
    _exit(128 + sig);
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
int runtime_sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
/* Patches may also write past an executable segment's end up to its 4 KiB page boundary: those
 * bytes are mapped with the segment on every host (and PS4) and unused by the game, so they hold
 * patch code that does not fit in place (quit_menu.py). */
static int patchable(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    if (mapped(segments, count, address, bytes)) return 1;
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t end = segments[i].address + segments[i].size, tail = (end + 4095) & ~(uint64_t)4095;
        if ((segments[i].flags & 1) && address >= end && bytes <= tail - end && address - end <= tail - end - bytes)
            return 1;
    }
    return 0;
}
/* LBPPC_POKE / LBPPC_POKE_LATE (test): off:hex[,off:hex...] byte writes at image offsets; `live` while the game
 * runs (code made writable for the write). `saved` keeps the bytes replaced, for undoing them. */
static unsigned char poke_saved[4096];
static size_t poke_saved_used;
static void apply_pokes(const char *p, Segment *segments, uint64_t ns, int live) {
    while (p && *p) {
        char *end; uint64_t off=strtoull(p,&end,16), n=0;
        if (*end!=':') break;
        unsigned char bytes[256];
        for (p=end+1; isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) && n<sizeof(bytes); p+=2, ++n) {
            char byte[3]={p[0],p[1],0};
            bytes[n]=(unsigned char)strtoul(byte,NULL,16);
        }
        if (n && patchable(segments,ns,off,n)) {
            DWORD old=0;
            if (live) VirtualProtect(image+off,n,PAGE_EXECUTE_READWRITE,&old);
            if (poke_saved_used+n<=sizeof(poke_saved)) { memcpy(poke_saved+poke_saved_used,image+off,n); poke_saved_used+=n; }
            memcpy(image+off,bytes,n);
            if (live) { VirtualProtect(image+off,n,old,&old); FlushInstructionCache(GetCurrentProcess(),image+off,n); }
            printf("Runtime: poked %" PRIu64 " bytes at image offset %#" PRIx64 "%s\n",n,off,live ? " (live)" : "");
        }
        if (*p==',') ++p;
    }
}
static struct { Segment *segments; uint64_t count; } late_pokes;
static DWORD WINAPI late_poke_thread(LPVOID arg) {
    (void)arg;
    const char *at=getenv("LBPPC_POKE_AT"), *span=getenv("LBPPC_POKE_FOR"), *trigger=getenv("LBPPC_POKE_TRIGGER");
    /* LBPPC_POKE_TRIGGER=file: applied when the file appears (and removed), instead of after LBPPC_POKE_AT. */
    if (trigger) { while (remove(trigger)!=0) Sleep(50); }
    else Sleep((DWORD)(at ? strtoul(at,NULL,0) : 60)*1000);
    size_t first=poke_saved_used;
    apply_pokes(getenv("LBPPC_POKE_LATE"),late_pokes.segments,late_pokes.count,1);
    if (!span) return 0;
    Sleep((DWORD)strtoul(span,NULL,0)*1000);
    /* Undo: the saved bytes go back in the order they were taken. */
    size_t used=first;
    for (const char *p=getenv("LBPPC_POKE_LATE"); p && *p; ) {
        char *end; uint64_t off=strtoull(p,&end,16), n=0;
        if (*end!=':') break;
        for (p=end+1; isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]); p+=2) ++n;
        DWORD old=0;
        VirtualProtect(image+off,n,PAGE_EXECUTE_READWRITE,&old);
        memcpy(image+off,poke_saved+used,n); used+=n;
        VirtualProtect(image+off,n,old,&old); FlushInstructionCache(GetCurrentProcess(),image+off,n);
        printf("Runtime: unpoked %" PRIu64 " bytes at image offset %#" PRIx64 "\n",n,off);
        if (*p==',') ++p;
    }
    return 0;
}
/* BBPATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"BBPATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !patchable(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !patchable(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
            slots[nslots++]=target;
        }
        memcpy(image+offset,data,length);
        for (size_t s=0;s<nslots;++s) {
            uint64_t value;
            memcpy(&value,image+slots[s],8);
            value=(uint64_t)(uintptr_t)image+(value-base);
            memcpy(image+slots[s],&value,8);
        }
        rebased+=nslots;
        bytes+=length;
    }
    if (fgetc(f)!=EOF) fail("trailing data in patch file");
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes applied, %" PRIu64 " pointers rebased\n",count,bytes,rebased);
}
/* Restarts the game through run.sh (the settings menu: a new render resolution is a patch
 * applied at start). Descriptors are closed first so the old GPU device and its memory are
 * released before the new process opens its own. */
void runtime_restart(void) {
    fflush(NULL);
#ifdef _WIN32
    /* lbppc: run.py starts the game again when it ends with this code (the menu's Apply and restart). */
    puts("Runtime: restart requested");
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(),75);
#else
    puts("Runtime: restarting through run.sh");
    syscall(SYS_close_range, 3u, ~0u, 0u);
    execlp("bash", "bash", "run.sh", (char *)NULL);
    perror("runtime_restart: exec");
    _exit(1);
#endif
}

#ifdef _WIN32
/* --start-test [boot file]: the start up to the patch memory, without the game (tools/start_test.py runs it many
 * times). The stub pool as main() reserves it, the image placed as the game places it (its size from the boot file's
 * header; nothing else of the game is read), then what lies within 2 GiB of the image and the patch blocks taken
 * as the patches take them. Exit 0 when every block came from the pool, 1 otherwise. */
static void start_test_map(uintptr_t lo, uintptr_t hi) {
    ULONG_PTR stack_lo=0, stack_hi=0;
    GetCurrentThreadStackLimits(&stack_lo,&stack_hi);
    const uintptr_t heap=(uintptr_t)GetProcessHeap(), teb=(uintptr_t)NtCurrentTeb();
    MEMORY_BASIC_INFORMATION si={0}, hi_info={0};
    VirtualQuery((void *)stack_lo,&si,sizeof(si));
    VirtualQuery((void *)heap,&hi_info,sizeof(hi_info));
    for (uintptr_t at=lo; at<hi;) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void *)at,&mi,sizeof(mi)) || !mi.RegionSize) break;
        const uintptr_t base=(uintptr_t)mi.BaseAddress, end=base+mi.RegionSize;
        char name[MAX_PATH]="";
        if (mi.Type==MEM_IMAGE) GetModuleFileNameA((HMODULE)mi.AllocationBase,name,sizeof(name));
        const uintptr_t from=(uintptr_t)mi.AllocationBase;
        if (from && from==(uintptr_t)si.AllocationBase) strcpy(name,"(main thread stack)");
        else if (from && from==(uintptr_t)hi_info.AllocationBase) strcpy(name,"(process heap)");
        else if (teb>=base && teb<end) strcpy(name,"(TEB/PEB)");
        if (mi.State==MEM_FREE) { if (mi.RegionSize>=STUB_POOL) printf("Start map: %#llx-%#llx free (%llu KiB)\n",
                                      (unsigned long long)base,(unsigned long long)end,(unsigned long long)mi.RegionSize/1024); }
        else if (base<0x10000000) /* the low space: everything that is there */
            printf("Start map: %#llx-%#llx %s %s prot %#lx%s\n",(unsigned long long)base,(unsigned long long)end,
                   mi.Type==MEM_IMAGE ? "module" : mi.Type==MEM_MAPPED ? "mapped" : "private",name,
                   (unsigned long)mi.Protect,mi.State==MEM_RESERVE ? " reserved" : "");
        at=end;
    }
}
static int start_test(const char *boot) {
    const char *base=getenv("LBPPC_LOW_BASE");
    printf("Start test: LBPPC_LOW_BASE=%s\n",base ? base : "(not set)");
    if (stub_pool) printf("Start test: pool at %p after %d tries%s\n",(void *)stub_pool,stub_pool_tries,
                          stub_pool_protect_error ? ", its no-access protection failed" : "");
    else printf("Start test: no pool after %d tries (last error %lu)\n",stub_pool_tries,stub_pool_error);
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size=system_info.dwPageSize;
    uint64_t size=64u<<20;
    FILE *f=boot ? fopen(boot,"rb") : NULL;
    char magic[8];
    if (f && fread(magic,1,8,f)==8 && !memcmp(magic,"BBPROBE",7)) size=read64(f);
    if (f) fclose(f);
    image_size_hint=size;
    image=allocate(round_page(size));
    printf("Start test: image at %p (%llu KiB)\n",(void *)image,(unsigned long long)size/1024);
    const uintptr_t at=(uintptr_t)image;
    start_test_map(0x10000,at+UINT64_C(0x80000000));
    int blocks=0, from_pool=0;
    for (; blocks<4; ++blocks) {
        unsigned char *p=near_image_alloc_raw();
        if (!p) { printf("Start test: block %d: none (%s failed, error %lu)\n",blocks,
                         stub_alloc_step ? stub_alloc_step : "?",stub_alloc_error); break; }
        if (stub_pool && p>=stub_pool && p<stub_pool+STUB_POOL) ++from_pool;
        else printf("Start test: block %d outside the pool at %p\n",blocks,(void *)p);
    }
    const int ok=blocks==4 && from_pool==4;
    printf("Start test: %s (%d of 4 blocks, %d from the pool)\n",ok ? "pool placed" : "FAILED",blocks,from_pool);
    fflush(stdout);
    return ok ? 0 : 1;
}
#endif
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
#ifdef _WIN32
    stub_pool_reserve();
#endif
    check_cpu();
    runtime_env_compat_report(); /* LittleBigPlanet 3 PC's LBP3_* names, mapped before main (runtime_env_compat.c) */
#ifdef _WIN32
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps), and the guest
     * TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_memory_reserve();
    runtime_thread_tcb_offset();
    if (argc>=2 && !strcmp(argv[1],"--start-test")) return start_test(argc>2 ? argv[2] : NULL);
    /* Test, no window and no GPU: the 60 fps hooks' memory with every free place in reach of the image taken. */
    if (argc>=2 && !strcmp(argv[1],"--hook-memory-test")) {
        SYSTEM_INFO si; GetSystemInfo(&si); page_size=si.dwPageSize;
        image_size_hint=24u<<20;
        image=allocate(round_page(image_size_hint));
        stub_pool_report();
        return runtime_lbp3_hook_memory_test(image);
    }
    /* Windows 11 throttles a process whose window is not in front (EcoQoS: lower clocks, and
     * the 1 ms timer resolution ignored): the guest's timed waits then round to 15.6 ms. LBP3
     * fell from 30 to 15 FPS a few minutes into every unattended session. */
    PROCESS_POWER_THROTTLING_STATE throttling={
        .Version=PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        .ControlMask=PROCESS_POWER_THROTTLING_EXECUTION_SPEED|PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
        .StateMask=0};
    SetProcessInformation(GetCurrentProcess(),ProcessPowerThrottling,&throttling,sizeof(throttling));
    timeBeginPeriod(1);
#endif
    int cpu_only = 0, strict_imports = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *update=NULL, *system_files=NULL, *user_dir=NULL, *patch_file=NULL;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--update") && i+1<argc) update=argv[++i];
        else if (!strcmp(argv[i], "--system") && i+1<argc) system_files=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--content-profile file] [--app0 dir] [--update dir] [--system dir] [--user dir] [--patches file] [--timeout seconds] | --vulkan-only\n", argv[0]);
        return 1;
    }
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"BBCONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
    /* lbppc: the update in a folder of its own (shadPS4's layout): its files over the game's, its sce_sys the one
       read (param.sfo, npbind.dat). --system: the system files in a folder of their own (a PKG tool's Sc0), shown
       as /app0/sce_sys. No folder is written. */
    char sys_dir[4096]="";
    if (app0) snprintf(sys_dir,sizeof(sys_dir),"%s/sce_sys",app0);
    if (app0 && update) {
        char probe_sfo[4096]; FILE *exists;
        snprintf(probe_sfo,sizeof(probe_sfo),"%s/sce_sys/param.sfo",update);
        if ((exists=fopen(probe_sfo,"rb"))) { fclose(exists); snprintf(sys_dir,sizeof(sys_dir),"%s/sce_sys",update); }
        runtime_file_set_update(update);
    }
    if (app0 && system_files) snprintf(sys_dir,sizeof(sys_dir),"%s",system_files);
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
        /* The GPU side's first-start shader build reads the game's archives (vk_pipeline_serialization.cpp): the
           update's folder first when it has one of its own (its files replace the game's), then the game's. */
#ifdef _WIN32
        _putenv_s("BB_APP0", app0);
        _putenv_s("BB_APP0_UPDATE", update ? update : "");
#else
        setenv("BB_APP0", app0, 1);
        setenv("BB_APP0_UPDATE", update ? update : "", 1);
#endif
        if (system_files) {
            runtime_file_mount("/app0/sce_sys",system_files);
            runtime_file_mount("/hostapp/sce_sys",system_files);
            printf("Runtime: system files from %s\n",system_files);
        }
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/param.sfo",sys_dir);
        if (runtime_sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || runtime_sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
        char serial[16]="", title[128]="", version[16]="";
        runtime_sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        runtime_sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        runtime_sfo_value(sfo,"APP_VER",version,sizeof(version),NULL);
        /* npbind.dat (online sign-in's NP communication id) from the first of: the folder param.sfo came from, the
           Sc0, the game's own sce_sys. An update needn't carry one, and before the update was kept in a folder of its
           own the game's copy was always there. */
        char np_dir[4096];
        snprintf(np_dir,sizeof(np_dir),"%s",sys_dir);
        const char *np_candidates[3]={sys_dir,system_files,NULL};
        char game_sys[4096];
        snprintf(game_sys,sizeof(game_sys),"%s/sce_sys",app0);
        np_candidates[2]=game_sys;
        for (int i=0;i<3;++i) {
            char npbind[4200]; FILE *exists;
            if (!np_candidates[i]) continue;
            snprintf(npbind,sizeof(npbind),"%s/npbind.dat",np_candidates[i]);
            if ((exists=fopen(npbind,"rb"))) { fclose(exists); snprintf(np_dir,sizeof(np_dir),"%s",np_candidates[i]); break; }
        }
        bbnet_configure(np_dir,serial,title,version);
    }
    bbgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    {   /* lbppc (#63): under Wine/Proton, which Wine and which wait mechanism (fsync/esync/ntsync are set by Proton). */
        const char *wine=compat_wine_version();
        if (wine) {
            const char *sleep_off=getenv("LBPPC_WINE_SLEEP");
            const char *fsync=getenv("WINEFSYNC"), *esync=getenv("WINEESYNC"), *ntsync=getenv("WINENTSYNC");
            const char *no_fsync=getenv("PROTON_NO_FSYNC"), *no_esync=getenv("PROTON_NO_ESYNC"), *no_ntsync=getenv("PROTON_NO_NTSYNC");
            printf("Wine: %s; sleeps %s; WINEFSYNC=%s WINEESYNC=%s WINENTSYNC=%s PROTON_NO_FSYNC=%s PROTON_NO_ESYNC=%s PROTON_NO_NTSYNC=%s\n",
                   wine,sleep_off && sleep_off[0]=='0' ? "on the waitable timer (LBPPC_WINE_SLEEP=0)" : "in the process (NtDelayExecution)",
                   fsync ? fsync : "-",esync ? esync : "-",ntsync ? ntsync : "-",
                   no_fsync ? no_fsync : "-",no_esync ? no_esync : "-",no_ntsync ? no_ntsync : "-");
        }
    }
    if (getenv("BB_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"BB_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    if (timeout_seconds) CloseHandle(CreateThread(NULL,0,watchdog_thread,(LPVOID)(uintptr_t)timeout_seconds,0,NULL));
    if (getenv("BB_WATCH_ADDR") || getenv("BB_WATCH_IMAGE")) {
        watch_address=getenv("BB_WATCH_ADDR") ? strtoull(getenv("BB_WATCH_ADDR"),NULL,0) : 0;
        CloseHandle(CreateThread(NULL,0,watch_all_threads,NULL,0,NULL));
    }
    if (getenv("LBPPC_TRAP_RANGE") && read_trap_exact()) CloseHandle(CreateThread(NULL,0,trap_range_thread,NULL,0,NULL));
    /* The launcher passes 0 when its Debug switch is off. */
    if (getenv("LBPPC_PROFILE") && strcmp(getenv("LBPPC_PROFILE"),"0")) CloseHandle(CreateThread(NULL,0,profile_threads,NULL,0,NULL));
    if (getenv("LBPPC_MXCSR_CENSUS"))
        CloseHandle(CreateThread(NULL,0,mxcsr_census,(LPVOID)(uintptr_t)strtoul(getenv("LBPPC_MXCSR_CENSUS"),NULL,0),0,NULL));
    if (getenv("LBPPC_FPTRAP"))
        CloseHandle(CreateThread(NULL,0,fptrap_threads,(LPVOID)(uintptr_t)strtoul(getenv("LBPPC_FPTRAP"),NULL,0),0,NULL));
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    alarm(timeout_seconds); /* 0 disables the watchdog */
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file; run prepare.py first");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "BBPROBE1", 8) && memcmp(magic, "BBPROBE2", 8) && memcmp(magic,"BBPROBE3",8) && memcmp(magic,"BBPROBE4",8) && memcmp(magic,"BBPROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
#ifdef _WIN32
    image_size_hint=size;
#endif
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "BBPROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"BBPROBE5",8);
    int linked=!memcmp(magic,"BBPROBE3",8) || !memcmp(magic,"BBPROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* BBPROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
        procparam=read64(f);
        for (int i=0;i<4;++i) main_tls[i]=read64(f);
        module_count=read64(f);
        if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
            x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
        }
        nb=read64(f);
    } else if (linked) {
        LinkedModule *x=&modules[0];
        module_count=1;
        x->base=read64(f); x->size=read64(f); x->init=read64(f);
        x->tls_address=read64(f); x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=2; nb=read64(f);
        procparam=read64(f);
        if (!memcmp(magic,"BBPROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || (x->init && (x->init<x->base || x->init-x->base>=x->size)) ||
                (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                                   x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
                fail("invalid linked module metadata");
        }
        if (nb>import_count) fail("invalid binding count");
        for (uint64_t i=0;i<nb;++i) {
            uint64_t index=read64(f),address=read64(f),kind=read64(f);
            int inside=0;
            for (uint64_t m=0;m<module_count;++m)
                if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
            if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
            bindings[index]=address; binding_kinds[index]=kind;
        }
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    char title[128]="LBPPC", serial[16]="UNKNOWN", sfo[4096];
    uint32_t attributes=0;
    snprintf(sfo,sizeof(sfo),"%s/param.sfo",sys_dir[0] ? sys_dir : "./sce_sys");
    runtime_sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
    runtime_sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
    runtime_sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
    image = allocate(round_page(size));
#ifdef _WIN32
    stub_pool_report();
#endif
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    runtime_sampler_start(image, size); /* LBPPC_SAMPLE=<s>: thread samples + flip watchdog (runtime_sampler.c) */
    if (!cpu_only) {
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        BbGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,1920,1080};
        /* lbppc: a window opens at LBPPC_RENDER_RES (its aspect: ultrawide is not letterboxed into 16:9); the
           GPU layer fits it to the screen. */
        unsigned render_w=0, render_h=0;
        /* M-R13: with LBPPC_OUTPUT_RES (display buffers above the render size) the window opens at that size. */
        const char *window_size=getenv("LBPPC_OUTPUT_RES") && *getenv("LBPPC_OUTPUT_RES") ? getenv("LBPPC_OUTPUT_RES")
                                                                                          : getenv("LBPPC_RENDER_RES");
        if (window_size && sscanf(window_size,"%ux%u",&render_w,&render_h)==2 &&
            render_w>=640 && render_h>=360 && render_w<=4480 && render_h<=4320) {
            gpu.width=render_w; gpu.height=render_h;
        }
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        if (bbgpu_init(&gpu)) fail("GPU initialization failed");
        /* The in-game menu's Players / Trophies / Recording pages (merge M-R7), the on-screen keyboard's pad. */
        static const Lbp3RuntimeServices services={runtime_trophy_count,runtime_trophy_get,runtime_pad_player,
                                                   runtime_file_user_dir,runtime_pad_keyboard_read};
        lbp3gpu_set_runtime(&services);
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,bbgpu_symbol_count());
    }
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            uintptr_t resolved = runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved && relocs[i].kind == 1) resolved = trace_wrap(resolved, runtime_import_name(names[relocs[i].value]));
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    /* BB_LIST_UNRESOLVED=1: every import still bound to a trap (it would stop the game when called), then exit. */
    if (getenv("BB_LIST_UNRESOLVED")) {
        unsigned char *listed=calloc(import_count ? import_count : 1,1);
        unsigned count=0;
        for (uint64_t i = 0; listed && i < nr; ++i) {
            uint64_t index=relocs[i].value;
            if (!relocs[i].kind || listed[index] || runtime_resolve(names[index], relocs[i].kind == 2)) continue;
            if (native_libc && bindings[index]) continue;
            listed[index]=1; ++count;
            printf("UNRESOLVED %s %s\n", names[index], runtime_import_name(names[index]));
        }
        printf("UNRESOLVED total %u\n", count);
        fflush(stdout);
        _Exit(0);
    }
    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    /* LBPPC_POKE=off:hex[,off:hex...] (test): byte writes at image offsets, after the patches. */
    apply_pokes(getenv("LBPPC_POKE"),segments,ns,0);
    /* LBPPC_POKE_LATE=spec with LBPPC_POKE_AT=seconds (test): the same, that long after the start (in a level),
       and undone LBPPC_POKE_FOR seconds later if given. */
    if (getenv("LBPPC_POKE_LATE")) {
        late_pokes.segments=segments; late_pokes.count=ns;
        CloseHandle(CreateThread(NULL,0,late_poke_thread,NULL,0,NULL));
    }
    /* LBPPC_PROCESS_AFFINITY=mask (test): every thread of the process on those host cores. */
    if (getenv("LBPPC_PROCESS_AFFINITY")) SetProcessAffinityMask(GetCurrentProcess(),(DWORD_PTR)strtoull(getenv("LBPPC_PROCESS_AFFINITY"),NULL,0));
    { extern uintptr_t lbppc_image_base; lbppc_image_base=(uintptr_t)image; }
    render_res_install();
    custom_server_install();
    language_install();
    voice_fallback_install();
    quit_menu_install();
    friend_log_install();
    net_log_install();
    frame_skip_install();
    level_limits_install();
    lbp2_log_install();
    guards_install();
    hooks_install(getenv("BB_HOOK"));
    sync_log_install();
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    exact_math_install();
    /* LittleBigPlanet 3 PC's 60 fps mode and free camera (runtime_lbp3_60fps.c, merge step S1): after ours, so its byte
       checks see our rewrites done (docs/merge/CLASH.md); LBP3_60FPS unset (mode 0) and LBP3_FREECAM unset install
       nothing. */
    if (!cpu_only) runtime_lbp3_60fps_install(image, size);
    /* Their Discord status in the game (runtime_discord.c, merge step X2): the "Place:" log always, the status itself
       only with LBPPC_DISCORD_IN_GAME=1. After the 60 fps install, which checks the image it reads the place from. */
    if (!cpu_only) runtime_discord_start();
    stub_memory_seal();
#ifdef _WIN32
    /* LBPPC_START_TEST_EXIT=1 (tools/start_test.py --game): the start ends here, once the patches are in. */
    if (getenv("LBPPC_START_TEST_EXIT") && getenv("LBPPC_START_TEST_EXIT")[0]=='1') {
        printf("Start test: game start reached the patches: %d blocks, %zu KiB of the pool used\n",stub_block_count,
               stub_pool_used/1024);
        fflush(NULL);
        TerminateProcess(GetCurrentProcess(),0); /* no destructors: GPU and audio threads are running */
    }
#endif
    protect(traps, round_page((import_count + 1) * 32), 5);
    /* Each page goes straight to its final protection (a later segment wins, as before), never
       through no access: another thread that already found the image (a mod DLL's memory
       watcher) faulted when it read it between the two steps. */
    size_t page_count = round_page(size) / page_size;
    unsigned char *page_flags = calloc(page_count ? page_count : 1, 1);
    if (!page_flags) fail("out of memory");
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        size_t first = segments[i].address / page_size;
        size_t end = (segments[i].address + round_page(segments[i].size) + page_size - 1) / page_size;
        for (size_t p = first; p < end && p < page_count; ++p) page_flags[p] = (unsigned char)segments[i].flags;
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    for (size_t p = 0; p < page_count;) {
        size_t run = p;
        while (run < page_count && page_flags[run] == page_flags[p]) ++run;
        protect(image + p * page_size, (run - p) * page_size, page_flags[p]);
        p = run;
    }
    free(page_flags);
    if (!executable_entry) fail("entry is not executable");
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=!modules[m].init; /* 0: no initializer */
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_set_procparam(image+procparam);
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            if (!modules[m].init) continue;
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    /* The online session starts with the game (lbppc: LBP3's when signed in locally, LBPPC_NP_USER). */
    if ((getenv("LBPPC_NP_USER") && *getenv("LBPPC_NP_USER")) ||
        (getenv("BB_SHADNET_NPID") && *getenv("BB_SHADNET_NPID"))) bbnet_initialize();
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    runtime_guest_fp_state();
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    runtime_guest_fp_state();
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
