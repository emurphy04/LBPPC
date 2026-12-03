/* lbppc: the game process's sandbox (Windows; on Linux the list of the game's places, for bubblewrap in
 * runtime_container.c, and the check that it runs inside). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "runtime_input_config.h"
#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#define SEP "\\"
#else
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#define SEP "/"
#define MAX_PATH PATH_MAX
#define _stricmp strcmp
#endif

/* lbppc: the game's code, and every level, object and file it reads from the server or from other players, runs here
 * natively, outside the PS4's sandbox, so before the game starts the process limits itself (Windows):
 * 1. A job of its own that allows no other process, and the child-process mitigation: an exploit cannot start a
 *    program (a shell, something it downloaded). DLLs are never loaded from the network or from a file a
 *    low-integrity process could have written.
 * 2. Low integrity, as a browser's tabs: from then on it writes only where it is let (labelled low): its own folders
 *    in user/ (saves, caches, logs, the game's temp0, download0 and data), user/trophies.log,
 *    lbppc.ini (the in-game menu), input.ini and upscalers.ini. Not the launcher's settings (user/launcher.json),
 *    the modules or patches it loads, its program files, or anything else of the user's: an exploit cannot stay on the PC or plant
 *    code that runs outside. Reading is unchanged. Skipped, and said so, when a folder cannot be labelled (a drive
 *    without permissions, such as FAT or exFAT): the game would no longer save there.
 * Applied once, when the runtime attaches the game's main thread (runtime_thread_attach_main): after the process
 * may have started again for its memory range (runtime_memory.c) and its image is mapped, before any game code runs.
 * LBPPC_SANDBOX=0 turns both off (troubleshooting). */
#ifdef _WIN32
static int sandbox_is_low(const wchar_t *path, int dir) {
    PACL sacl=NULL;
    PSECURITY_DESCRIPTOR sd=NULL;
    int low=0;
    if (GetNamedSecurityInfoW(path,SE_FILE_OBJECT,LABEL_SECURITY_INFORMATION,NULL,NULL,NULL,&sacl,&sd)==ERROR_SUCCESS && sacl) {
        for (DWORD i=0;i<sacl->AceCount;++i) {
            ACE_HEADER *ace;
            if (!GetAce(sacl,i,(void **)&ace) || ace->AceType!=SYSTEM_MANDATORY_LABEL_ACE_TYPE) continue;
            PSID sid=(PSID)&((SYSTEM_MANDATORY_LABEL_ACE *)ace)->SidStart;
            const DWORD rid=*GetSidSubAuthority(sid,*GetSidSubAuthorityCount(sid)-1);
            const BYTE inherit=OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE;
            if (rid==SECURITY_MANDATORY_LOW_RID && (!dir || (ace->AceFlags&inherit)==inherit)) low=1;
        }
    }
    if (sd) LocalFree(sd);
    return low;
}
/* A folder (and what it holds, and what is made in it later) or one file, writable at low integrity. */
static int sandbox_label_low(const wchar_t *path, int dir) {
    if (sandbox_is_low(path,dir)) return 1;
    PSECURITY_DESCRIPTOR sd=NULL;
    PACL sacl=NULL;
    BOOL present=FALSE, defaulted=FALSE;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(dir ? L"S:(ML;OICI;NW;;;LW)" : L"S:(ML;;NW;;;LW)",
                                                              SDDL_REVISION_1,&sd,NULL)) return 0;
    const int ok=GetSecurityDescriptorSacl(sd,&present,&sacl,&defaulted) && present &&
                 SetNamedSecurityInfoW((LPWSTR)path,SE_FILE_OBJECT,LABEL_SECURITY_INFORMATION,NULL,NULL,NULL,sacl)==ERROR_SUCCESS;
    LocalFree(sd);
    return ok;
}
static int sandbox_writable(const char *base, const char *name, int dir) {
    char narrow[MAX_PATH];
    wchar_t wide[MAX_PATH];
    snprintf(narrow,sizeof(narrow),"%s%s%s",base,*name ? "\\" : "",name);
    if (!MultiByteToWideChar(CP_ACP,0,narrow,-1,wide,MAX_PATH)) return 0;
    if (dir) CreateDirectoryW(wide,NULL);
    else if (GetFileAttributesW(wide)==INVALID_FILE_ATTRIBUTES) return 1; /* made later, if at all, by the launcher */
    if (sandbox_label_low(wide,dir)) return 1;
    fprintf(stderr,"Sandbox: %s cannot be made writable at low integrity (error %lu)\n",narrow,GetLastError());
    return 0;
}
#endif
#ifndef _WIN32
/* Linux: no labels; the folder is made (bubblewrap binds only what exists). */
static int sandbox_writable(const char *base, const char *name, int dir) {
    char path[MAX_PATH];
    snprintf(path,sizeof(path),"%s%s%s",base,*name ? SEP : "",name);
    if (dir) mkdir(path,0755);
    return 1;
}
#endif
static int sandbox_exists(const char *path) {
#ifdef _WIN32
    return GetFileAttributesA(path)!=INVALID_FILE_ATTRIBUTES;
#else
    return access(path,F_OK)==0;
#endif
}
static void sandbox_make_dir(const char *path) {
#ifdef _WIN32
    CreateDirectoryA(path,NULL);
#else
    mkdir(path,0755);
#endif
}
/* What the game writes once it runs (runtime_file.c, runtime_savedata.c, runtime_services.c, shadPS4's user folders,
 * the DLSS data folder), in LBPPC's user folder and in shadPS4's ("user", the same one unless
 * LBPPC_USER_DIR is set): made and labelled low. visit, if given, sees each one (runtime_container.c grants them to
 * the AppContainer). */
int runtime_sandbox_prepare(const char *user_dir, void (*visit)(const char *path, int dir, int writable)) {
    /* saves: the launcher's other save files (LBPPC_SAVE_DIR, <user>/saves/<name>/savedata; scripts/save_files.py). */
    static const char *const folders[]={"temp0","download0","data","savedata","saves","cache","shader","log","dlss",
                                        "screenshots","captures","game_data","temp","home","download","trophy"};
    /* Read only. shadPS4 makes the first ones when first asked for a path, which may be later: made now. addcont
       holds the DLC (runtime_content.c). */
    static const char *const read_only[]={"sys_modules","cheats","patches","custom_trophy","custom_configs","fonts",
                                          "custom_modules","addcont"};
    const char *bases[]={user_dir,"user"};
    int labelled=1;
    char path[MAX_PATH];
    for (int b=0;b<2;++b) {
        if (!bases[b] || !*bases[b] || (b==1 && bases[0] && !_stricmp(bases[0],"user"))) continue;
        sandbox_make_dir(bases[b]);
        for (size_t i=0;i<sizeof(folders)/sizeof(*folders);++i) {
            labelled&=sandbox_writable(bases[b],folders[i],1);
            snprintf(path,sizeof(path),"%s" SEP "%s",bases[b],folders[i]);
            if (visit) visit(path,1,1);
        }
        for (size_t i=0;i<sizeof(read_only)/sizeof(*read_only);++i) {
            snprintf(path,sizeof(path),"%s" SEP "%s",bases[b],read_only[i]);
            sandbox_make_dir(path);
            if (visit) visit(path,1,0);
        }
    }
    snprintf(path,sizeof(path),"%s" SEP "trophies.log",user_dir && *user_dir ? user_dir : "user");
    FILE *f=fopen(path,"ab"); /* appended to on each trophy: made now so it can be labelled */
    if (f) fclose(f);
    labelled&=sandbox_writable(path,"",0);
    if (visit) visit(path,0,1);
    snprintf(path,sizeof(path),"%s" SEP "toggles.txt",user_dir && *user_dir ? user_dir : "user");
    if (visit && sandbox_exists(path)) visit(path,0,0); /* read: LBPPC_TOGGLES */
    /* lbppc.ini (BB_CONFIG) and input.ini beside it, where the game reads them (runtime_input_config.c). */
    char ini[MAX_PATH], input[MAX_PATH];
    const char *config=getenv("BB_CONFIG");
    snprintf(ini,sizeof(ini),"%s",config && *config ? config : "lbppc.ini");
    if (!input_config_path(input,sizeof(input))) snprintf(input,sizeof(input),"input.ini");
    /* The game writes input.ini's defaults when there is none (input_config_load), which it can't once sandboxed (in
       the AppContainer, or at low integrity: the folder is not its own): made now, with the same text, so the
       launcher's Controls page and the in-game menu find it. */
    if (!sandbox_exists(input)) {
        FILE *w=fopen(input,"wb");
        if (w) {
            fputs(input_config_default_text(),w);
            fclose(w);
            printf("Sandbox: %s made with the default controls (the game can't create it once sandboxed)\n",input);
        }
    }
    /* upscalers.ini: what this GPU can run, written by the game at each start into its working folder
       (vk_temporal_upscaler.cpp) for the launcher and the menu; the folder is not the game's, so the file is made now. */
    if (!sandbox_exists("upscalers.ini")) {
        FILE *w=fopen("upscalers.ini","ab");
        if (w) fclose(w);
    }
    const char *const files[]={ini,input,"upscalers.ini"};
    for (size_t i=0;i<sizeof(files)/sizeof(*files);++i) {
        labelled&=sandbox_writable(files[i],"",0);
        if (visit && sandbox_exists(files[i])) visit(files[i],0,1);
    }
    return labelled;
}
int runtime_sandbox_in_container(void) {
#ifdef _WIN32
    HANDLE token=NULL;
    DWORD is_container=0, size=0;
    if (OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) {
        GetTokenInformation(token,TokenIsAppContainer,&is_container,sizeof(is_container),&size);
        CloseHandle(token);
    }
    return is_container!=0;
#else
    /* Started for it (runtime_container.c) and in its PID namespace: process 1 is bubblewrap's. */
    const char *inside=getenv("LBPPC_CONTAINER");
    if (!inside || inside[0]!='1') return 0;
    char comm[32]="";
    FILE *f=fopen("/proc/1/comm","r");
    if (f) {
        if (!fgets(comm,sizeof(comm),f)) comm[0]=0;
        fclose(f);
    }
    return !strncmp(comm,"bwrap",5);
#endif
}
void runtime_sandbox_install(void) {
#ifdef _WIN32
    static int installed;
    if (installed) return;
    installed=1;
    const char *setting=getenv("LBPPC_SANDBOX");
    if (setting && setting[0]=='0') { puts("Sandbox: off (LBPPC_SANDBOX=0)"); return; }

    int no_programs=1, local_dlls=1;
    HANDLE job=CreateJobObjectW(NULL,NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits={0};
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit=1;
    if (!job || !SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits)) ||
        !AssignProcessToJobObject(job,GetCurrentProcess())) {
        fprintf(stderr,"Sandbox: no job limiting processes (error %lu)\n",GetLastError());
        no_programs=0;
    }
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY child={0};
    child.NoChildProcessCreation=1;
    if (!SetProcessMitigationPolicy(ProcessChildProcessPolicy,&child,sizeof(child))) {
        fprintf(stderr,"Sandbox: child-process policy not set (error %lu)\n",GetLastError());
        no_programs=0;
    }
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images={0};
    images.NoRemoteImages=1;
    images.NoLowMandatoryLabelImages=1;
    if (!SetProcessMitigationPolicy(ProcessImageLoadPolicy,&images,sizeof(images))) {
        fprintf(stderr,"Sandbox: image-load policy not set (error %lu)\n",GetLastError());
        local_dlls=0;
    }

    const char *user=runtime_file_user_dir();
    const int labelled=runtime_sandbox_prepare(user,NULL);
    const int contained=runtime_sandbox_in_container();

    int low=contained; /* an AppContainer's token is low already (runtime_container.c) */
    if (labelled || contained) {
        /* Temporary files go to a folder it can still write: at low integrity, or in the AppContainer (which inherits
           the user's TEMP and can't write there; user\temp is given to it). */
        char temp[MAX_PATH];
        snprintf(temp,sizeof(temp),"%s\\temp",user ? user : "user");
        char full[MAX_PATH];
        if (GetFullPathNameA(temp,sizeof(full),full,NULL)) {
            SetEnvironmentVariableA("TEMP",full);
            SetEnvironmentVariableA("TMP",full);
            char assignment[MAX_PATH+8];
            snprintf(assignment,sizeof(assignment),"TEMP=%s",full);
            _putenv(assignment);
            snprintf(assignment,sizeof(assignment),"TMP=%s",full);
            _putenv(assignment);
        }
    }
    if (labelled && !contained) {
        HANDLE token=NULL;
        PSID sid=NULL;
        if (OpenProcessToken(GetCurrentProcess(),TOKEN_ADJUST_DEFAULT|TOKEN_QUERY,&token) &&
            ConvertStringSidToSidW(L"S-1-16-4096",&sid)) {
            TOKEN_MANDATORY_LABEL label={{sid,SE_GROUP_INTEGRITY}};
            low=SetTokenInformation(token,TokenIntegrityLevel,&label,sizeof(label)+GetLengthSid(sid));
        }
        if (!low) fprintf(stderr,"Sandbox: integrity not lowered (error %lu)\n",GetLastError());
        if (sid) LocalFree(sid);
        if (token) CloseHandle(token);
    } else if (!labelled && !contained) {
        fputs("Sandbox: low integrity skipped (the folders above could not be labelled): the game keeps the user's "
              "own rights\n",stderr);
    }
    printf("Sandbox: %s; %s; %s\n",no_programs ? "no other programs" : "other programs allowed",
           local_dlls ? "DLLs from local files only" : "DLLs from anywhere",
           contained ? "AppContainer, reading and writing only what it was given" :
           low ? "low integrity, writing only to its own folders" : "normal integrity");
#endif
}
