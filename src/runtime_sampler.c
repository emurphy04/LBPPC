/* Hang diagnosis on Windows: thread samples and a flip watchdog. From LittleBigPlanet 3 PC's src/runtime_sampler.c
 * (sethlikepie, Emre_exe), merge step L3, cut to these two parts as Ethan decided: their crash filter, host fault
 * handler, debug-register watch (LBP3_WATCH), 1 ms profiler and import tracing are not taken (probe.c's crash
 * handling, BB_WATCH_ADDR / LBPPC_WATCH_ADDR and LBPPC_PROFILE stay the only ones). Both parts are off unless
 * LBPPC_SAMPLE (LBP3_SAMPLE, the alias layer) is set:
 *   LBPPC_SAMPLE=<seconds>: every <seconds>, each other thread of the process is suspended and its RIP, frame-pointer
 *     chain and return addresses near RSP printed ("SAMPLE n begin/end"). Guest addresses as image offsets (g+0x...),
 *     host ones raw, or module+offset with LBPPC_SAMPLE_HOST=1.
 *   with it, the flip watchdog: LBPPC_HANG_SECONDS=<s> (default 8, 0 = off) without a completed VideoOut flip (once
 *     the game has flipped) writes hang_report.txt in the work directory: GPU state (bbgpu: timeline wait, queue
 *     trace, breadcrumbs) and every thread's stack with host frames; a second snapshot at 4x <s>; a flip re-arms it.
 * The Linux build has probe.c's SIGALRM watchdog instead (this file then does nothing). */
#include "runtime.h"
#include "gpu/lbp3gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>

static uintptr_t image_lo, image_hi;
static DWORD sampler_tid;

/* The sampler formats into a buffer while the other thread is suspended and prints after resuming
 * it: that thread may hold the stdout, heap or environment lock (printf/LocalFree/getenv while it is
 * suspended deadlocked the sampler and, through stdout, the game). */
typedef struct { char text[4096]; size_t n; } LineBuf;
static void put(LineBuf *b, const char *fmt, ...) __attribute__((format(printf,2,3)));
static void put(LineBuf *b, const char *fmt, ...) {
    if (b->n>=sizeof(b->text)-1) return;
    va_list ap; va_start(ap,fmt);
    int w=vsnprintf(b->text+b->n,sizeof(b->text)-b->n,fmt,ap);
    va_end(ap);
    if (w>0) b->n+=(size_t)w;
    if (b->n>sizeof(b->text)-1) b->n=sizeof(b->text)-1;
}
static void print_address(LineBuf *b, uint64_t a) {
    if (a>=image_lo && a<image_hi) put(b," g+0x%llx",(unsigned long long)(a-image_lo));
    else put(b," %llx",(unsigned long long)a);
}
static int read_qword(uint64_t address, uint64_t *out) {
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery((void *)(uintptr_t)address,&info,sizeof(info)) || info.State!=MEM_COMMIT ||
        (info.Protect&(PAGE_NOACCESS|PAGE_GUARD)) || address+8>(uint64_t)(uintptr_t)info.BaseAddress+info.RegionSize) return 0;
    *out=*(volatile uint64_t *)(uintptr_t)address;
    return 1;
}
static void describe_host(uint64_t a, char *out, size_t size) {
    if (a>=image_lo && a<image_hi) { snprintf(out,size,"g+0x%llx",(unsigned long long)(a-image_lo)); return; }
    HMODULE m=NULL; char path[MAX_PATH]="";
    if (a>0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)(uintptr_t)a,&m) &&
        m && GetModuleFileNameA(m,path,sizeof(path))) {
        const char *slash=strrchr(path,'\\');
        snprintf(out,size,"%s+0x%llx",slash ? slash+1 : path,(unsigned long long)(a-(uintptr_t)m));
    } else snprintf(out,size,"%llx",(unsigned long long)a);
}
static int is_code(uint64_t a) {
    if (a>=image_lo && a<image_hi) return 1;
    MEMORY_BASIC_INFORMATION info;
    return a>0x10000 && VirtualQuery((void *)(uintptr_t)a,&info,sizeof(info)) && info.State==MEM_COMMIT &&
           (info.Protect&(PAGE_EXECUTE|PAGE_EXECUTE_READ|PAGE_EXECUTE_READWRITE|PAGE_EXECUTE_WRITECOPY)) && info.Type==MEM_IMAGE;
}
/* One line per thread of this process except `skip`: RIP, frame-pointer chain and code addresses
 * found on the stack. Everything is read while the thread is suspended (VirtualQuery and plain
 * reads only: no locks); names and text are made after it runs again. host: also host frames
 * (module+offset) on the stack. */
static void dump_threads(FILE *out, int host, DWORD skip) {
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    if (snap==INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te={.dwSize=sizeof(te)};
    for (BOOL ok=Thread32First(snap,&te);ok;ok=Thread32Next(snap,&te)) {
        if (te.th32OwnerProcessID!=GetCurrentProcessId() || te.th32ThreadID==skip || te.th32ThreadID==GetCurrentThreadId()) continue;
        HANDLE t=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,te.th32ThreadID);
        if (!t) continue;
        /* CPU ms (user+kernel) this thread used since the previous sample: busy threads stand out. */
        double cpu_ms=-1;
        {
            enum { SLOTS=1024 };
            static DWORD ids[SLOTS]; static uint64_t last[SLOTS];
            FILETIME a,b,k,u;
            if (GetThreadTimes(t,&a,&b,&k,&u)) {
                uint64_t now=((uint64_t)k.dwHighDateTime<<32|k.dwLowDateTime)+((uint64_t)u.dwHighDateTime<<32|u.dwLowDateTime);
                unsigned slot=te.th32ThreadID%SLOTS;
                uint64_t prev=ids[slot]==te.th32ThreadID ? last[slot] : 0;
                ids[slot]=te.th32ThreadID; last[slot]=now;
                cpu_ms=(double)(now-prev)/1e4;
            }
        }
        wchar_t *wname=NULL;
        char name[64]="";
        if (SUCCEEDED(GetThreadDescription(t,&wname)) && wname) {
            WideCharToMultiByte(CP_UTF8,0,wname,-1,name,sizeof(name),NULL,NULL);
            LocalFree(wname);
        }
        for (char *p=name;*p;++p) if (*p=='\n' || *p=='\r') *p=' ';
        uint64_t rip=0, fps[24], stack[14];
        int nfp=0, nstack=0, got=0;
        if (SuspendThread(t)!=(DWORD)-1) {
            CONTEXT c={.ContextFlags=CONTEXT_CONTROL|CONTEXT_INTEGER};
            if (GetThreadContext(t,&c)) {
                got=1; rip=c.Rip;
                uint64_t fp=c.Rbp, ret;
                for (int i=0;i<24 && fp && !(fp&7);++i) {
                    uint64_t next;
                    if (!read_qword(fp+8,&ret) || !read_qword(fp,&next)) break;
                    fps[nfp++]=ret;
                    if (next<=fp) break;
                    fp=next;
                }
                /* Leaf or frame-pointer-less code: also guest (and host) return addresses near RSP. */
                for (int i=0;i<(host ? 1024 : 256) && nstack<(host ? 14 : 8);++i) {
                    uint64_t v;
                    if (!read_qword(c.Rsp+8*(uint64_t)i,&v)) break;
                    if ((v>=image_lo && v<image_hi) || (host && is_code(v))) stack[nstack++]=v;
                }
            }
            ResumeThread(t);
        }
        CloseHandle(t);
        if (!got) continue;
        LineBuf line; /* the sampler and the hang watchdog may both run */
        line.n=0;
        char where[160];
        put(&line,"  T%lu [%s] cpu %.0f ms rip",te.th32ThreadID,name,cpu_ms);
        if (host && !(rip>=image_lo && rip<image_hi)) { describe_host(rip,where,sizeof(where)); put(&line," %s",where); }
        else print_address(&line,rip);
        put(&line," | fp:");
        for (int i=0;i<nfp;++i) {
            if (host && !(fps[i]>=image_lo && fps[i]<image_hi) && is_code(fps[i])) { describe_host(fps[i],where,sizeof(where)); put(&line," %s",where); }
            else print_address(&line,fps[i]);
        }
        put(&line," | stack:");
        for (int i=0;i<nstack;++i) {
            if (stack[i]>=image_lo && stack[i]<image_hi) print_address(&line,stack[i]);
            else { describe_host(stack[i],where,sizeof(where)); put(&line," %s",where); }
        }
        put(&line,"\n");
        fputs(line.text,out);
    }
    CloseHandle(snap);
}
static void sample_once(unsigned round) {
    static int host=-1;
    if (host<0) { const char *e=getenv("LBPPC_SAMPLE_HOST"); host=e && *e && *e!='0'; }
    printf("SAMPLE %u begin\n",round);
    dump_threads(stdout,host,sampler_tid);
    printf("SAMPLE %u end\n",round);
    fflush(stdout);
}
static DWORD WINAPI sampler(void *arg) {
    DWORD period=(DWORD)(uintptr_t)arg;
    for (unsigned round=1;;++round) {
        Sleep(period*1000);
        sample_once(round);
    }
    return 0;
}
static void hang_report(double stalled_s, int snapshot, uint64_t flips) {
    static int file_started;
    fflush(stdout);
    FILE *out=fopen("hang_report.txt",file_started ? "a" : "w");
    file_started=1;
    if (!out) out=stderr;
    time_t now=time(NULL);
    char stamp[64]="?";
    strftime(stamp,sizeof(stamp),"%Y-%m-%d %H:%M:%S",localtime(&now));
    fprintf(out,"HANG: no VideoOut flip completed for %.1f s (snapshot %d) at %s; flips completed %llu, submitted by the guest %llu\n",
            stalled_s,snapshot,stamp,(unsigned long long)flips,(unsigned long long)lbp3gpu_flips_submitted());
    fflush(out);
    lbp3gpu_hang_report(out);
    fprintf(out,"HANG: threads (cpu = ms used since the previous snapshot):\n");
    fflush(out);
    dump_threads(out,1,0);
    fputc('\n',out);
    if (out!=stderr) fclose(out);
    fprintf(stderr,"HANG: no flip for %.1f s; report in hang_report.txt\n",stalled_s);
    fflush(stderr);
}
static DWORD WINAPI hang_watchdog(void *arg) {
    const ULONGLONG limit_ms=(ULONGLONG)(uintptr_t)arg*1000;
    uint64_t last=lbp3gpu_flips_done();
    ULONGLONG last_change=GetTickCount64();
    int snapshots=0;
    for (;;) {
        Sleep(250);
        const uint64_t flips=lbp3gpu_flips_done();
        const ULONGLONG now=GetTickCount64();
        if (flips!=last) {
            if (snapshots) { printf("Watchdog: flips resumed after %.1f s\n",(now-last_change)/1e3); fflush(stdout); }
            last=flips; last_change=now; snapshots=0;
            continue;
        }
        if (!flips) continue; /* not flipping yet (loading, shader compile at start) */
        const ULONGLONG stalled=now-last_change;
        if ((snapshots==0 && stalled>=limit_ms) || (snapshots==1 && stalled>=limit_ms*4)) {
            ++snapshots;
            hang_report(stalled/1e3,snapshots,flips);
        }
    }
    return 0;
}
/* lbp3 (merge M-R8, diagnostics; LittleBigPlanet 3 PC's LBP3_PROFILE_HOST part of their 1 ms profiler, for their
 * tools/hostprof.py): LBPPC_PROFILE_HOST_FILE=<file> with LBPPC_PROFILE_THREADS=<word>[,<word>...]: every
 * LBPPC_PROFILE_HOST_MS (1) ms each thread whose name contains a word is suspended, and when it is in host code its
 * stack is unwound with the x64 unwind tables and appended to <file>, between LBPPC_PROFILE_HOST_FROM and
 * LBPPC_PROFILE_HOST_TO seconds after start (default 0..1e9). Records (little endian, their format): u32 tag;
 * 0xffff0000|slot: 64-byte thread name; 0xfffe0000: u64 exe base; 0xfffd0000: u64 base, u64 size, 64-byte module
 * name; else tag = slot, u32 ms since start, u32 depth, depth x u64 frames (leaf first). A sample in game code is
 * counted with depth 1 (its RIP). Off unless both are set. Their guest-stack report and timeline are not taken. */
#define HOSTPROF_DEPTH 32
#define HOSTPROF_THREADS 16
static int unwind_host(const CONTEXT *start, uint64_t *out, int max) {
    CONTEXT c=*start; int n=0;
    while (n<max && c.Rip>0x10000) {
        out[n++]=c.Rip;
        if (c.Rip>=image_lo && c.Rip<image_hi) break; /* guest code: no unwind data */
        DWORD64 base=0; PRUNTIME_FUNCTION f=RtlLookupFunctionEntry(c.Rip,&base,NULL);
        if (!f) { uint64_t ra; if (!read_qword(c.Rsp,&ra)) break; c.Rip=ra; c.Rsp+=8; continue; }
        void *handler_data=NULL; DWORD64 frame=0;
        uint64_t rsp=c.Rsp;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,f,&c,&handler_data,&frame,NULL);
        if (c.Rsp<=rsp) break;
    }
    return n;
}
static DWORD WINAPI host_profiler(void *arg) {
    const char *words=arg;
    DWORD ids[HOSTPROF_THREADS]; HANDLE handles[HOSTPROF_THREADS]; char names[HOSTPROF_THREADS][64]; unsigned nthreads=0;
    HANDLE timer=CreateWaitableTimerExW(NULL,NULL,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    const char *path=getenv("LBPPC_PROFILE_HOST_FILE"), *from=getenv("LBPPC_PROFILE_HOST_FROM"),
               *to=getenv("LBPPC_PROFILE_HOST_TO"), *period=getenv("LBPPC_PROFILE_HOST_MS");
    FILE *hostf=fopen(path,"wb");
    if (!hostf) { printf("Runtime: host profile: cannot write %s\n",path); fflush(stdout); return 0; }
    const double host_from=from ? atof(from) : 0, host_to=to ? atof(to) : 1e9;
    const long long period_ms=period && atoi(period)>0 ? atoi(period) : 1;
    { uint32_t tag=0xfffe0000u; uint64_t b=(uint64_t)(uintptr_t)GetModuleHandleA(NULL); fwrite(&tag,4,1,hostf); fwrite(&b,8,1,hostf); }
    static unsigned char hostbuf[1<<16]; size_t hostn=0; uint32_t named=0; int modules_written=0;
    const ULONGLONG t0=GetTickCount64(); ULONGLONG last_scan=0, last_write=t0; uint64_t recorded=0;
    for (;;) {
        LARGE_INTEGER due={.QuadPart=-10000LL*period_ms};
        if (timer && SetWaitableTimer(timer,&due,0,NULL,NULL,FALSE)) WaitForSingleObject(timer,INFINITE); else Sleep(1);
        const ULONGLONG now=GetTickCount64();
        const double secs=(double)(now-t0)/1000.0;
        if (secs>=host_to) break;
        if (now-last_scan>=1000) { /* pick up new threads */
            last_scan=now;
            HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
            THREADENTRY32 te={.dwSize=sizeof(te)};
            for (BOOL ok=snap!=INVALID_HANDLE_VALUE && Thread32First(snap,&te);ok && nthreads<HOSTPROF_THREADS;ok=Thread32Next(snap,&te)) {
                if (te.th32OwnerProcessID!=GetCurrentProcessId() || te.th32ThreadID==GetCurrentThreadId()) continue;
                int known=0;
                for (unsigned i=0;i<nthreads;++i) known|=ids[i]==te.th32ThreadID;
                if (known) continue;
                HANDLE t=OpenThread(THREAD_SUSPEND_RESUME|THREAD_GET_CONTEXT|THREAD_QUERY_INFORMATION,FALSE,te.th32ThreadID);
                if (!t) continue;
                char name[64]="";
                wchar_t *wname=NULL;
                if (SUCCEEDED(GetThreadDescription(t,&wname)) && wname) { WideCharToMultiByte(CP_UTF8,0,wname,-1,name,sizeof(name),NULL,NULL); LocalFree(wname); }
                int match=0;
                char list[256]; snprintf(list,sizeof(list),"%s",words);
                for (char *w=strtok(list,",");w && name[0];w=strtok(NULL,",")) match|=strstr(name,w)!=NULL;
                if (!match) { CloseHandle(t); continue; }
                ids[nthreads]=te.th32ThreadID; handles[nthreads]=t; snprintf(names[nthreads],64,"%s",name); ++nthreads;
                printf("Runtime: host profile: thread '%s'\n",name); fflush(stdout);
            }
            if (snap!=INVALID_HANDLE_VALUE) CloseHandle(snap);
        }
        if (secs<host_from) continue;
        for (unsigned i=0;i<nthreads;++i) {
            if (hostn+16+8*HOSTPROF_DEPTH>sizeof(hostbuf)) break;
            if (SuspendThread(handles[i])==(DWORD)-1) continue;
            CONTEXT c={.ContextFlags=CONTEXT_FULL};
            uint64_t st[HOSTPROF_DEPTH]; int d=0;
            if (GetThreadContext(handles[i],&c)) d=unwind_host(&c,st,HOSTPROF_DEPTH);
            ResumeThread(handles[i]);
            if (d>0) {
                uint32_t hdr[3]={i,(uint32_t)(now-t0),(uint32_t)d};
                memcpy(hostbuf+hostn,hdr,12); hostn+=12; memcpy(hostbuf+hostn,st,8*(size_t)d); hostn+=8*(size_t)d;
                ++recorded;
            }
        }
        if (hostn>sizeof(hostbuf)/2 || now-last_write>=5000) { /* every thread resumed: safe to write */
            last_write=now;
            for (unsigned i=0;i<nthreads && i<32;++i) if (!(named&(1u<<i))) {
                uint32_t tag=0xffff0000u|i; fwrite(&tag,4,1,hostf); fwrite(names[i],64,1,hostf); named|=1u<<i;
            }
            if (hostn && !modules_written) {
                modules_written=1;
                HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,GetCurrentProcessId());
                MODULEENTRY32W me={.dwSize=sizeof(me)};
                for (BOOL ok=snap!=INVALID_HANDLE_VALUE && Module32FirstW(snap,&me);ok;ok=Module32NextW(snap,&me)) {
                    uint32_t tag=0xfffd0000u; uint64_t mb=(uint64_t)(uintptr_t)me.modBaseAddr, ms=me.modBaseSize; char mn[64]={0};
                    WideCharToMultiByte(CP_UTF8,0,me.szModule,-1,mn,sizeof(mn)-1,NULL,NULL);
                    fwrite(&tag,4,1,hostf); fwrite(&mb,8,1,hostf); fwrite(&ms,8,1,hostf); fwrite(mn,64,1,hostf);
                }
                if (snap!=INVALID_HANDLE_VALUE) CloseHandle(snap);
            }
            fwrite(hostbuf,1,hostn,hostf); hostn=0; fflush(hostf);
        }
    }
    for (unsigned i=0;i<nthreads && i<32;++i) if (!(named&(1u<<i))) {
        uint32_t tag=0xffff0000u|i; fwrite(&tag,4,1,hostf); fwrite(names[i],64,1,hostf);
    }
    fwrite(hostbuf,1,hostn,hostf); fclose(hostf);
    printf("Runtime: host profile done: %llu samples in %s\n",(unsigned long long)recorded,path); fflush(stdout);
    for (unsigned i=0;i<nthreads;++i) CloseHandle(handles[i]);
    return 0;
}
static void host_profiler_start(void) {
    const char *path=getenv("LBPPC_PROFILE_HOST_FILE"), *words=getenv("LBPPC_PROFILE_THREADS");
    if (!path || !*path || !words || !*words) return;
    static char copy[256];
    snprintf(copy,sizeof(copy),"%s",words);
    HANDLE h=CreateThread(NULL,0,host_profiler,copy,0,NULL);
    if (h) { SetThreadDescription(h,L"lbppc-host-profiler"); SetThreadPriority(h,THREAD_PRIORITY_TIME_CRITICAL); CloseHandle(h); }
    printf("Runtime: host profile of threads matching '%s' into %s\n",copy,path);
    fflush(stdout);
}
void runtime_sampler_start(const void *image, uint64_t size) {
    image_lo=(uintptr_t)image; image_hi=image_lo+size;
    host_profiler_start(); /* merge M-R8: off unless LBPPC_PROFILE_HOST_FILE and LBPPC_PROFILE_THREADS */
    const char *env=getenv("LBPPC_SAMPLE");
    const int seconds=env ? atoi(env) : 0;
    if (seconds<=0) return;
    const char *hang=getenv("LBPPC_HANG_SECONDS");
    const int hang_seconds=hang && *hang ? atoi(hang) : 8;
    if (hang_seconds>0) {
        HANDLE h=CreateThread(NULL,0,hang_watchdog,(void *)(uintptr_t)hang_seconds,0,NULL);
        if (h) { SetThreadDescription(h,L"lbppc-watchdog"); CloseHandle(h); }
        printf("Runtime: hang watchdog: hang_report.txt after %d s without a flip (LBPPC_HANG_SECONDS)\n",hang_seconds);
    }
    HANDLE h=CreateThread(NULL,0,sampler,(void *)(uintptr_t)seconds,0,&sampler_tid);
    if (h) { SetThreadDescription(h,L"lbppc-sampler"); CloseHandle(h); }
    printf("Runtime: sampler every %d s (image %p, %llu bytes)\n",seconds,image,(unsigned long long)size);
    fflush(stdout);
}
#else
void runtime_sampler_start(const void *image, uint64_t size) { (void)image; (void)size; }
#endif
