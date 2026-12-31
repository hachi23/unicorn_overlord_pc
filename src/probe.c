/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <time.h>
#include "runtime.h"
#include "cpu_compat.h"
#include "unicorn_build.h"
#include "unicorn_refresh.h"
#include "unicorn_true_zenoiran.h"
#include "unicorn_battle_preview.h"
#include "unicorn_battle_timer.h"
#include "unicorn_render_scale.h"
#include "unicorn_ultrawide.h"
#include "unicorn_button_icons.h"
#include "unicorn_native_settings.h"
#include "unicorn_exit_game.h"
#include "native_gfx.h"
#include "re_watch.h"
#include "unicorn_mouse.h"
#include "gpu/vwgpu.h"
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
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
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
int vulkan_smoke(void);
int gpu_device(void);

static void check_cpu_features(void) {
    const CpuCompatCaps c = cpu_compat_detect();
    if (!c.has_avx) {
        fprintf(stderr,
                "STOP: CPU lacks required x86-64 AVX instruction set.\n"
                "PS4 game binaries require AVX (Intel Sandy Bridge 2nd-gen Core / AMD Bulldozer, 2011+).\n");
        fflush(stderr);
        exit(1);
    }
}

static void fail(const char *message) { fprintf(stderr, "ERROR: %s\n", message); exit(1); }
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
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
void runtime_describe_address(char *out, size_t size, uintptr_t address) { describe_address(out,size,address); }
static DWORD WINAPI hang_dump(void *seconds) {
    for (;;) { Sleep((DWORD)(uintptr_t)seconds*1000); runtime_thread_dump(); runtime_report(); }
    return 0;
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
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    if (gpu_enabled) vwgpu_dump_guest_writes(info);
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
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    if (cpu_compat_handle_win32(info)) return EXCEPTION_CONTINUE_EXECUTION;
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* GPU page tracking (write-protected guest pages) is resolved first. */
        if (gpu_enabled && vwgpu_handle_fault(info,(void *)record->ExceptionInformation[1])) return EXCEPTION_CONTINUE_EXECUTION;
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in vw_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)vw_longjmp;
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
        if (ours) return fatal_exception(info);
    }
    /* VW_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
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
    /* Pre-Haswell CPU instruction emulation & lazy JIT patching (BMI1 / MOVBE / LZCNT). */
    if ((sig == SIGILL || sig == SIGTRAP) && cpu_compat_handle_linux(sig, context)) return;
    /* GPU page tracking (write-protected guest pages) is resolved first. */
    if (gpu_enabled && sig == SIGSEGV && vwgpu_handle_fault(context, info->si_addr)) return;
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
    if (gpu_enabled) vwgpu_dump_guest_writes(context);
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
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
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
/* Writes a jump from image+at to `stub`; the rest of the replaced bytes become nops (the stub
 * replays them). 0 when the stub is out of relative-jump range. */
static int jump_reaches(uint64_t at, const unsigned char *stub) {
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    return delta >= INT32_MIN && delta <= INT32_MAX;
}
static int install_jump(uint64_t at, unsigned length, unsigned char *stub) {
    if (!jump_reaches(at, stub)) return 0;
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, length - 5);
    return 1;
}

/* Render scale: VW_RENDER_SCALE=<factor> or render_resolution= in vw.ini draws the game at
 * 1920x1080 times the factor (src/unicorn_render_scale.h); the
 * presenter averages it down to the window. */
static int render_scale_prefix(const char *text, const char *prefix) {
    for (; *prefix; ++text, ++prefix)
        if ((*text | 0x20) != *prefix) return 0;
    return 1;
}

/* A resolution name of the in-game menu (vw_graphics.h Resolutions) or a factor. */
static float render_scale_value(const char *text) {
    while (*text == ' ' || *text == '\t') ++text;
    if (render_scale_prefix(text, "native") || render_scale_prefix(text, "1080p")) return 1.0f;
    if (render_scale_prefix(text, "480p")) return 4.0f / 9.0f;
    if (render_scale_prefix(text, "720p")) return 2.0f / 3.0f;
    if (render_scale_prefix(text, "900p")) return 5.0f / 6.0f;
    if (render_scale_prefix(text, "1440p")) return 4.0f / 3.0f;
    if (render_scale_prefix(text, "1800p")) return 5.0f / 3.0f;
    if (render_scale_prefix(text, "4k") || render_scale_prefix(text, "2160p")) return 2.0f;
    return strtof(text, NULL);
}

/* The environment variable, else key= in vw.ini (VW_CONFIG), into value (empty when neither). */
static void startup_setting(const char *env_name, const char *key, char *value, size_t size) {
    value[0] = 0;
    const char *env = getenv(env_name);
    if (env && *env) {
        snprintf(value, size, "%s", env);
        return;
    }
    const char *config = getenv("VW_CONFIG");
    FILE *f = config ? fopen(config, "r") : NULL;
    const size_t length = strlen(key);
    char line[256];
    while (f && fgets(line, sizeof(line), f))
        if (!strncmp(line, key, length) && line[length] == '=') {
            snprintf(value, size, "%s", line + length + 1);
            value[strcspn(value, "\r\n")] = 0;
        }
    if (f) fclose(f);
}

/* VW_RENDER_SCALE, else render_resolution= in vw.ini (the menu's "Render resolution",
 * applied on restart). */
static float render_scale_setting(void) {
    char value[64];
    startup_setting("VW_RENDER_SCALE", "render_resolution", value, sizeof(value));
    return value[0] ? render_scale_value(value) : 1.0f;
}

/* VW_ASPECT_RATIO, else aspect_ratio= in vw.ini (the menu's "Aspect ratio", applied on
 * restart): "16:9" (the default), "16:10" (Steam Deck / WUXGA, Vert+), "21:9" (64:27, 2560x1080),
 * "32:9" or any "W:H" between 4:3 and 4:1. */
static float aspect_ratio_setting(void) {
    char value[64];
    startup_setting("VW_ASPECT_RATIO", "aspect_ratio", value, sizeof(value));
    float w = 0.0f, h = 0.0f;
    if (!strcmp(value, "21:9")) w = 64.0f, h = 27.0f;
    else if (sscanf(value, "%f:%f", &w, &h) != 2) w = 16.0f, h = 9.0f;
    const float ratio = w > 0.0f && h > 0.0f ? w / h : 0.0f;
    if (ratio >= 1.25f && ratio <= 4.0f) {
        if (ratio > 16.0f / 9.0f - 0.001f && ratio < 16.0f / 9.0f + 0.001f)
            return 16.0f / 9.0f;
        return ratio;
    }
    return 16.0f / 9.0f;
}

/* Unicorn Overlord: the CUSA36381 builds the code changes know (src/unicorn_build.h), from
 * param.sfo: v01.04 (APP_VER 01.04), or the Hong Kong base game 01.00 master 1.05 (APP_VER
 * 01.00, VERSION 01.05). Sets unicorn_build; 0 for any other game or version. */
static int unicorn_known_build(const char *app0) {
    char path[4096], serial[32] = "", app[32] = "", master[32] = "";
    snprintf(path, sizeof(path), "%s/sce_sys/param.sfo", app0 ? app0 : ".");
    sfo_value(path, "TITLE_ID", serial, sizeof(serial), NULL);
    sfo_value(path, "APP_VER", app, sizeof(app), NULL);
    sfo_value(path, "VERSION", master, sizeof(master), NULL);
    if (strcmp(serial, "CUSA36381")) return 0;
    if (!strcmp(app, "01.04")) unicorn_build = UNICORN_V0104;
    else if (!strcmp(app, "01.00") && !strcmp(master, "01.05")) unicorn_build = UNICORN_HK0105;
    else return 0;
    return 1;
}

/* Unicorn Overlord: the render size of this launch, 0x0 when native. Any other size runs the
 * game's PS4 Pro path (VW_NEO_MODE) with its 3840x2160 replaced: the Pro path lays out every
 * 2D layer from the target size, so 720p and 900p keep the 1080p framing too. An aspect ratio
 * wider than 16:9 widens the size (src/unicorn_ultrawide.h). */
static int unicorn_render_size(const char *app0, uint32_t *width, uint32_t *height) {
    if (!unicorn_known_build(app0)) return 0;
    float scale = render_scale_setting();
    if (!(scale > 0.0f)) scale = 1.0f;
    if (scale < 0.5f) scale = 0.5f;
    if (scale > 2.0f) scale = 2.0f;
    const float aspect = aspect_ratio_setting();
    if (scale > 0.999f && scale < 1.001f && aspect == 16.0f / 9.0f) return 0;
    if (aspect < 16.0f / 9.0f - 0.001f) {
        /* Vert+ (e.g. 16:10): keep 1920*scale width (720p -> 1280x800, native -> 1920x1200). */
        *width = (uint32_t)(1920.0f * scale + 0.5f) & ~1u;
        *height = (uint32_t)((float)*width / aspect + 0.5f) & ~1u;
    } else {
        *height = (uint32_t)(1080.0f * scale + 0.5f) & ~1u;
        *width = (uint32_t)((float)*height * aspect + 0.5f) & ~1u;
    }
    return 1;
}

static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

/* The variables below that this launch set itself. "Apply and restart" removes them: the next
 * launch inherits this environment, and a VW_NEO_MODE left over from 900p made a restart to
 * 1080p draw the Pro path at 3840x2160. */
static const char *render_scale_env[3];

/* keep: a value already set (VW_INTERNAL_* for testing) stays. */
static void set_render_scale_env(const char *name, const char *value, int keep) {
    const int had = getenv(name) != NULL;
    if (had && keep) return;
    set_env(name, value);
    if (had) return;
    for (unsigned i = 0; i < 3; ++i)
        if (!render_scale_env[i]) { render_scale_env[i] = name; break; }
}

static void forget_render_scale_env(void) {
    for (unsigned i = 0; i < 3 && render_scale_env[i]; ++i) {
#ifdef _WIN32
        _putenv_s(render_scale_env[i], "");
#else
        unsetenv(render_scale_env[i]);
#endif
    }
}

/* Before the GPU starts: the Pro path and a video output of the render size. Without the code
 * the patch expects the game stays native: the unpatched Pro path draws at 3840x2160, so 900p
 * picked on such an eboot ran at 4K. */
static int render_scale_ready, map_limit_ready;
static uint64_t renderbuffer_bytes; /* the RENDERBUFFER heap size when it grows, else 0 */
static uint32_t render_width, render_height; /* the size prepare_unicorn_render_scale chose */
static void prepare_unicorn_render_scale(const char *app0, uint64_t size) {
    uint32_t width, height;
    if (!unicorn_render_size(app0, &width, &height)) return;
    if ((width != 3840 || height != 2160) && !unicorn_render_scale_signature_match(image, size)) {
        printf("Render scale: unavailable (code signature); the game renders at 1920x1080\n");
        return;
    }
    if (width * 9 > height * 16 && !unicorn_ultrawide_signature_match(image, size)) {
        width = (height * 16 / 9) & ~1u;
        printf("Aspect ratio: unavailable (code signature); the game renders at 16:9\n");
        if (width == 1920 && height == 1080) return;
    } else if (width * 9 < height * 16 && !unicorn_vertplus_signature_match(image, size)) {
        height = (width * 9 / 16) & ~1u;
        printf("Aspect ratio: unavailable (code signature); the game renders at 16:9\n");
        if (width == 1920 && height == 1080) return;
    }
    render_width = width;
    render_height = height;
    render_scale_ready = 1;
    /* A larger RENDERBUFFER heap, and the direct memory it comes from (the game already takes
     * about 4.9 of the 5056 MiB). */
    const uint64_t renderbuffer = unicorn_renderbuffer_bytes(width, height);
    if (renderbuffer > UNICORN_RENDERBUFFER_PRO) {
        if (unicorn_renderbuffer_signature_match(image, size)) {
            renderbuffer_bytes = renderbuffer;
            runtime_memory_add_direct(renderbuffer - UNICORN_RENDERBUFFER_PRO);
        } else {
            /* 16:9 at this height fits the game's heap (3840x2160 at most). */
            width = render_width = (height * 16 / 9) & ~1u;
            printf("Aspect ratio: unavailable (render target memory, code signature); the game renders at 16:9\n");
        }
    }
    map_limit_ready = unicorn_map_limit_signature_match(image, size);
    if (!map_limit_ready && (width > 2880 || height > 1620))
        printf("Battle map: unavailable (code signature); drawn at 2880x1620 at most\n");
    char text[16];
    set_render_scale_env("VW_NEO_MODE", "1", 0);
    snprintf(text, sizeof(text), "%u", width);
    set_render_scale_env("VW_INTERNAL_WIDTH", text, 1);
    snprintf(text, sizeof(text), "%u", height);
    set_render_scale_env("VW_INTERNAL_HEIGHT", text, 1);
}

/* After relocation: Pro sizes below 4K replace the game's 3840x2160 immediates. */
static void install_unicorn_render_scale(void) {
    if (!render_scale_ready) return;
    const uint32_t width = render_width, height = render_height;
    if (width != 3840 || height != 2160) {
        for (unsigned i = 0; i < 3; ++i) {
            memcpy(image + unicorn_address(unicorn_width_imm[i]), &width, 4);
            memcpy(image + unicorn_address(unicorn_height_imm[i]), &height, 4);
        }
    }
    if (width * 9 > height * 16) {
        /* The floats the patched instructions read: a page near the image (as for the CRI hook). */
        float *values = allocate(page_size);
        if (!unicorn_ultrawide_apply(image, width, height, values))
            printf("Aspect ratio: unavailable (no memory in reach); the image is stretched\n");
        else
            printf("Aspect ratio: %.3f (%ux%u, Hor+), experimental\n", (double)width / height, width, height);
        protect(values, page_size, 4);
    } else if (width * 9 < height * 16) {
        float *values = allocate(page_size);
        if (!unicorn_vertplus_apply(image, width, height, values))
            printf("Aspect ratio: unavailable (no memory in reach); the image is stretched\n");
        else
            printf("Aspect ratio: %.3f (%ux%u, Vert+), experimental\n", (double)width / height, width, height);
        protect(values, page_size, 4);
    }
    if (map_limit_ready && (width > 2880 || height > 1620)) {
        const float widthf = (float)width, heightf = (float)height;
        for (unsigned i = 0; i < 2; ++i) {
            memcpy(image + unicorn_address(unicorn_map_width_imm[i]), &width, 4);
            memcpy(image + unicorn_address(unicorn_map_height_imm[i]), &height, 4);
        }
        memcpy(image + unicorn_address(unicorn_map_width_float), &widthf, 4);
        memcpy(image + unicorn_address(unicorn_map_height_float), &heightf, 4);
        printf("Battle map: %ux%u (the game's Pro limit is 2880x1620)\n", width, height);
    }
    if (renderbuffer_bytes) {
        memcpy(image + unicorn_address(unicorn_renderbuffer_size), &renderbuffer_bytes, 8);
        printf("Render targets: %" PRIu64 " MiB (the game's Pro heap is %" PRIu64 " MiB)\n",
               renderbuffer_bytes >> 20, UNICORN_RENDERBUFFER_PRO >> 20);
    }
    printf("Render scale: %ux%u (PS4 Pro path)\n", width, height);
}

/* Unicorn Overlord: a hook after the game's CRI decompressor (FUN_001fdfc0), which every
 * compressed CPK file passes through: the button icon layout (src/unicorn_button_icons.h).
 * VW_CRILAYLA_STATS=1 also prints how much the game decompresses and how long it takes. */
#define UNICORN_CRILAYLA_OFFSET 0x1fdfc0
/* The first bytes of FUN_001fdfc0 in v01.04: push rbp; push r15; push r14 (the 5 bytes the jump
 * replaces, copied to the trampoline), then the rest of its prologue. */
static const unsigned char unicorn_crilayla_signature[] = {
    0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x89, 0xcf, 0x49, 0x63, 0xc8};
typedef int (ABI *CriDecompress)(void *, const uint8_t *, int, uint8_t *, int);
static CriDecompress cri_decompress;
static int crilayla_stats;
static volatile uint64_t crilayla_calls, crilayla_bytes, crilayla_ns, crilayla_reported;

static uint64_t monotonic_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (uint64_t)((double)t.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
#endif
}

/* CUSA36381 01.04. The normal update runs input and all five object
 * passes. On intermediate frames run only the final-frame draw traversal.
 * Never run object cleanup, controller polling or the end pass twice. */
typedef void (ABI *RefreshUpdate)(unsigned char *);
typedef void (ABI *RefreshDraw)(void *, void *);
typedef void (ABI *RefreshSample)(unsigned char *, unsigned);
static _Thread_local uint64_t refresh_elapsed;
static _Thread_local unsigned refresh_samples;

typedef void (ABI *RefreshAdvance)(unsigned char *, int);
static void advance_track(unsigned char *track, int speed) {
    ((RefreshAdvance)(uintptr_t)(image + 0x16c00))(track, speed);
}

#include "unicorn_tracks.h"

static ABI void unicorn_variable_advance(unsigned char *track, int speed) {
    split_advance(track, speed);
}

static ABI void unicorn_variable_sample(unsigned char *track, unsigned flags) {
    if (track_active) {
        TrackAdvance *a = track_slot(track);
        advance_pending(track, a->epoch == track_epoch ? track_phase : 1000000000);
    }
    ((RefreshSample)(uintptr_t)(image + 0x16a40))(track, flags);
}

/* UcStCursor consumes a target velocity. The 60 Hz recurrence damps the
 * velocity first and then adds it to position. Integrate the same recurrence
 * between input reads. Never retain an object reference for dereferencing. */
typedef void (ABI *CursorMove)(unsigned char *, const float *);
static _Thread_local struct {
    uintptr_t id;
    float target[3], position[3];
    double dt;
    unsigned moves, extra;
} motion;

static unsigned char *refresh_ptr(const unsigned char *base, unsigned offset) {
    unsigned char *ptr;
    memcpy(&ptr, base + offset, sizeof(ptr));
    return ptr;
}

static int move_cursor(unsigned char *cursor, const float *target, double dt) {
    unsigned char *settings = refresh_ptr(image, 0x162d570);
    unsigned char *values = settings ? refresh_ptr(settings, 8) : NULL;
    if (!values || dt <= 0) return 0;
    int idle = !target[0] && !target[1] && !target[2];
    float rate;
    memcpy(&rate, values + 4 * (idle ? 0x70c : 0x70b), 4);
    if (!(rate > 0 && rate <= 1)) return 0;
    float pos[3], vel[3];
    memcpy(pos, cursor + 0xa0, sizeof(pos));
    memcpy(vel, cursor + 0xc0, sizeof(vel));
    double length = 0;
    for (int i = 0; i < 3; ++i) {
        double x = pos[i], v = vel[i];
        unicorn_motion(&x, &v, target[i], rate, dt);
        vel[i] = (float)v;
        pos[i] = (float)x;
        length += v * v;
    }
    if (idle && length < 0.01) {
        memset(vel, 0, sizeof(vel));
        memcpy(pos, cursor + 0xa0, sizeof(pos));
    }
    unsigned char *field = refresh_ptr(image, 0x234eed0);
    unsigned char *map = field ? refresh_ptr(field, 0xaef0) : NULL;
    if (map) {
        float bounds[4];
        memcpy(bounds, map + 0x710, sizeof(bounds));
        for (int i = 0; i < 2; ++i) {
            if (pos[i*2] < bounds[i]) pos[i*2] = bounds[i];
            if (pos[i*2] > bounds[i+2]) pos[i*2] = bounds[i+2];
        }
    }
    if (memcmp(cursor + 0xa0, pos, sizeof(pos))) {
        ++motion.moves;
        if (track_between) ++motion.extra;
    }
    memcpy(cursor + 0xa0, pos, sizeof(pos));
    memcpy(cursor + 0xc0, vel, sizeof(vel));
    memcpy(motion.position, pos, sizeof(pos));
    return 1;
}

static ABI void unicorn_variable_cursor(unsigned char *cursor, const float *target) {
    if (track_active && move_cursor(cursor, target, motion.dt)) {
        motion.id = (uintptr_t)cursor;
        memcpy(motion.target, target, sizeof(motion.target));
        motion.dt = 1;
    } else {
        motion.id = 0;
        ((CursorMove)(uintptr_t)(image + 0x457980))(cursor, target);
    }
}

static void continue_cursor(void) {
    if (!motion.id) return;
    unsigned char *manager = refresh_ptr(image, 0x234eec0);
    unsigned char *cursor = manager ? refresh_ptr(manager, 0xab8) : NULL;
    if ((uintptr_t)cursor != motion.id || refresh_ptr(cursor, 0) != image + CURSOR_VTABLE ||
        memcmp(cursor + 0xa0, motion.position, sizeof(motion.position)) ||
        !move_cursor(cursor, motion.target, motion.dt))
        motion.id = 0;
}

/* The game calls the final target clamp at 0x3cbeaa only for cursor
 * follow. Free pan, scripted moves and zoom all share the same camera. */
typedef void (ABI *CameraVector)(float *, const float *, float *, float, float, float);
typedef void (ABI *CameraView)(unsigned char *, unsigned);
static _Thread_local struct {
    uintptr_t pending, live;
    double dt;
    float rate, position[3];
    unsigned ticks, moves, views;
} follow;

static void clamp_camera(unsigned char *base) {
    ((RefreshUpdate)(uintptr_t)(image + 0x3cf5f0))(base);
}

static ABI void unicorn_follow_target(unsigned char *base) {
    clamp_camera(base);
    if (!track_active) return;
    follow.pending = follow.live = 0;
    unsigned char *field = refresh_ptr(image, 0x234eed0);
    unsigned char *camera = field ? refresh_ptr(field, 0xae38) : NULL;
    if (camera && camera + 0xa0 == base && refresh_ptr(camera, 0) == image + 0x14ef048 &&
        unicorn_follow_allowed(camera, field))
        follow.pending = (uintptr_t)base;
}

static void camera_vector(float *pos, const float *target, float *out,
                          float rate, float maximum, float minimum) {
    ((CameraVector)(uintptr_t)(image + 0x12dc0))(pos, target, out, rate, maximum, minimum);
}

static ABI void unicorn_follow_step(float *pos, const float *target, float *out,
                                    float rate, float maximum, float minimum) {
    uintptr_t base = follow.pending;
    follow.pending = 0;
    if (track_active && base && !out && rate > 0 && rate <= 1 && follow.dt > 0) {
        follow.live = base;
        follow.rate = rate;
        ++follow.ticks;
        rate = (float)unicorn_follow_rate(rate, follow.dt);
        maximum *= (float)follow.dt;
        minimum *= (float)follow.dt;
        follow.dt = 1;
    }
    camera_vector(pos, target, out, rate, maximum, minimum);
    if (base && base == follow.live) memcpy(follow.position, pos, sizeof(follow.position));
}

/* Reacquire both objects. A change of camera, mode or position cancels
 * continuation. The view builder consumes shake timers, so leave active
 * shake sequences entirely on the original path. */
static void continue_camera(void) {
    if (!follow.live || !(follow.dt > 0)) return;
    unsigned char *field = refresh_ptr(image, 0x234eed0);
    unsigned char *camera = field ? refresh_ptr(field, 0xae38) : NULL;
    unsigned char *manager = refresh_ptr(image, 0x234eec0);
    unsigned char *cursor = manager ? refresh_ptr(manager, 0xab8) : NULL;
    if (!camera || (uintptr_t)(camera + 0xa0) != follow.live ||
        refresh_ptr(camera, 0) != image + 0x14ef048 ||
        !cursor || refresh_ptr(cursor, 0) != image + CURSOR_VTABLE) return;
    unsigned mode;
    memcpy(&mode, manager + 0xab0, 4);
    if (mode > 1 || memcmp(camera + 0xb0, follow.position, 4) ||
        memcmp(camera + 0xb8, follow.position + 2, 4)) return;
    if (!unicorn_follow_allowed(camera, field)) return;

    unsigned char *base = camera + 0xa0;
    memcpy(base + 0x20, cursor + 0xa0, 4);
    memcpy(base + 0x28, cursor + 0xa8, 4);
    clamp_camera(base);
    float pos[4] = {follow.position[0], 0, follow.position[2], 1};
    float target[4] = {0, 0, 0, 1};
    memcpy(target, base + 0x20, 4);
    memcpy(target + 2, base + 0x28, 4);
    if (pos[0] == target[0] && pos[2] == target[2]) return;
    camera_vector(pos, target, NULL, (float)unicorn_follow_rate(follow.rate, follow.dt),
                  1000 * (float)follow.dt, (float)follow.dt);
    if (pos[0] == follow.position[0] && pos[2] == follow.position[2]) return;
    memcpy(base + 0x10, pos, 4);
    memcpy(base + 0x18, pos + 2, 4);
    memcpy(follow.position, pos, sizeof(follow.position));
    ++follow.moves;
    unsigned short state;
    memcpy(&state, camera + 0x14, 2);
    unsigned char corners[64];
    memcpy(corners, camera + 0x470, sizeof(corners));
    ((CameraView)(uintptr_t)(image + 0x3cc420))(camera, state);
    if (memcmp(corners, camera + 0x470, sizeof(corners))) ++follow.views;
}

static ABI void unicorn_refresh_sample(unsigned char *track, unsigned flags) {
    RefreshSample sample = (RefreshSample)(uintptr_t)(image + 0x16a40);
    if (!refresh_elapsed) {
        sample(track, flags);
        return;
    }
    unsigned char *owner;
    int32_t remaining, speed;
    uint16_t duration;
    memcpy(&owner, track + 0xb0, sizeof(owner));
    memcpy(&remaining, track + 0xb8, sizeof(remaining));
    memcpy(&duration, track + 0xd0, sizeof(duration));
    memcpy(&speed, owner + 0x260, sizeof(speed));
    const int32_t at = unicorn_sample_time(remaining, duration, speed, refresh_elapsed);
    if (at == remaining) {
        sample(track, flags);
        return;
    }
    /* Keep the game's interpolation curve. Restore its input and its
     * cached curve coefficients before the next simulation step. */
    unsigned char cache[24];
    memcpy(cache, track + 0xdc, sizeof(cache));
    memcpy(track + 0xb8, &at, sizeof(at));
    sample(track, flags);
    memcpy(track + 0xb8, &remaining, sizeof(remaining));
    memcpy(track + 0xdc, cache, sizeof(cache));
    ++refresh_samples;
}

static ABI void unicorn_refresh_update(unsigned char *state) {
    static UnicornClock clock;
    static unsigned frames, updates, redraws;
    const uint64_t now = monotonic_ns();
    const unsigned steps = track_table ? unicorn_variable_steps(&clock, now, &motion.dt)
                                       : unicorn_steps(&clock, now);
    if (track_table) {
        follow.dt = motion.dt;
        follow.pending = 0;
        if (steps) {
            motion.id = 0;
            follow.live = 0;
        }
        track_phase = (unsigned)clock.phase;
        track_epoch += steps != 0;
    }
    uint32_t planned;
    memcpy(&planned, state + 0x328, sizeof(planned));
    track_active = track_table && planned;
    if (planned) memcpy(state + 0x328, &steps, sizeof(steps));
    ((RefreshUpdate)(uintptr_t)(image + 0xaae0))(state);
    if (planned && !steps) {
        unsigned char *engine, *objects, *root;
        memcpy(&engine, image + 0x1603220, sizeof(engine));
        memcpy(&objects, engine + 0x50, sizeof(objects));
        memcpy(&root, objects + 0x10, sizeof(root));
        track_between = 1;
        if (track_active) {
            runtime_pad_between_updates();
            continue_cursor();
            continue_camera();
        }
        refresh_elapsed = now - clock.last_update;
        ((RefreshDraw)(uintptr_t)(image + 0x2b200))(objects, root);
        track_between = 0;
        refresh_elapsed = 0;
        ++redraws;
    }
    track_active = 0;
    updates += planned ? steps : 0;
    if (++frames == 600) {
        if (track_table && getenv("VW_FRAME_STATS"))
            printf("Variable: %u logic ticks, %u intermediate frames, %u track advances (%u intermediate) in %u frames\n",
                   updates, redraws, track_writes, track_extra, frames);
        else if (getenv("VW_FRAME_STATS"))
            printf("Refresh: %u updates, %u redraws, %u fractional track samples in %u frames\n",
                   updates, redraws, refresh_samples, frames);
        if (motion.moves && getenv("VW_FRAME_STATS"))
            printf("Variable: %u cursor moves (%u intermediate)\n", motion.moves, motion.extra);
        if (follow.ticks && getenv("VW_FRAME_STATS"))
            printf("Variable: %u follow ticks, %u intermediate camera moves, %u view changes\n",
                   follow.ticks, follow.moves, follow.views);
        follow.ticks = follow.moves = follow.views = 0;
        motion.moves = motion.extra = 0;
        track_extra = track_writes = 0;
        frames = updates = redraws = refresh_samples = 0;
    }
}

static void install_unicorn_refresh(uint64_t size) {
    const char *rate = getenv("VW_VARIABLE_FPS");
    int variable = rate && *rate && strcmp(rate, "0");
    if (!variable) rate = getenv("VW_HIGH_REFRESH");
    if (!rate || !*rate || !strcmp(rate, "0")) return;
    if (variable && (strlen(rate) > 3 || strspn(rate, "0123456789") != strlen(rate) ||
                     atoi(rate) < 61 || atoi(rate) > 240)) {
        printf("Variable: supply an integer rate from 61 to 240 Hz\n");
        return;
    }
    if ((!variable && strcmp(rate, "90") && strcmp(rate, "120")) ||
        unicorn_build != UNICORN_V0104 || !unicorn_refresh_supported(image, size)) {
        printf("Refresh: unsupported rate or game build (requires original CUSA36381 v01.04 timing functions)\n");
        return;
    }
    if (variable && !unicorn_variable_supported(image, size)) {
        printf("Variable: unsupported animation or cursor code\n");
        return;
    }
    const unsigned count = variable ? 6 : 2;
    const uint32_t calls[] = {0x41d54, 0x1a312, 0x1a016, 0x45697d, 0x3cbeaa, 0x3cf4ea};
    const uintptr_t hooks[] = {(uintptr_t)unicorn_refresh_update, (uintptr_t)(variable ?
        unicorn_variable_sample : unicorn_refresh_sample), (uintptr_t)unicorn_variable_advance,
        (uintptr_t)unicorn_variable_cursor, (uintptr_t)unicorn_follow_target,
        (uintptr_t)unicorn_follow_step};
    unsigned char *stubs = allocate(page_size);
    for (unsigned i = 0; i < count; ++i) {
        unsigned char *stub = stubs + i * 16;
        if (!jump_reaches(calls[i], stub)) {
            printf("Refresh: hook out of range\n");
            return;
        }
        stub[0] = 0x48; stub[1] = 0xb8; memcpy(stub + 2, &hooks[i], 8);
        stub[10] = 0xff; stub[11] = 0xe0;
    }
    if (variable) {
        track_table = calloc(TRACK_SLOTS, sizeof(*track_table));
        if (!track_table) {
            printf("Variable: track allocation failed\n");
            return;
        }
    }
    protect(stubs, page_size, 5);
    for (unsigned i = 0; i < count; ++i) {
        const int32_t rel = (int32_t)((intptr_t)(stubs + i * 16) - (intptr_t)(image + calls[i] + 5));
        memcpy(image + calls[i] + 1, &rel, sizeof(rel));
    }
    if (variable) printf("Variable: %s Hz ceiling, elapsed-time sprite tracks, 60 Hz logic\n", rate);
    else printf("Refresh: experimental %s Hz output, 60 Hz simulation\n", rate);
    set_env("VW_VBLANK_HZ", rate);
}

/* The caller (FUN_001fde10) passes the stream without its last 0x100 bytes, which are the
 * file's uncompressed header, and the output after that header. */
static ABI int unicorn_cri_decompress_hook(void *context, const uint8_t *src, int srclen, uint8_t *dst, int dstlen) {
    const uint64_t start = crilayla_stats ? monotonic_ns() : 0;
    /* The game decompresses in place (the output overwrites the stream), so the header first. */
    unsigned char header[BUTTON_ICONS_HEADER];
    const int sprite = srclen > 0 && !memcmp(src + srclen, "FMBS", 4);
    if (sprite) memcpy(header, src + srclen, sizeof(header));
    const int result = cri_decompress(context, src, srclen, dst, dstlen);
    if (sprite && result > 0 && result == dstlen && button_icons_loaded(header, dst, (uint64_t)dstlen))
        printf("Button icons: %u button groups in Interface_Button.mbs\n", button_icons.groups);
    if (crilayla_stats) {
        __atomic_add_fetch(&crilayla_ns, monotonic_ns() - start, __ATOMIC_RELAXED);
        __atomic_add_fetch(&crilayla_calls, 1, __ATOMIC_RELAXED);
        const uint64_t bytes = __atomic_add_fetch(&crilayla_bytes, (uint64_t)(dstlen > 0 ? dstlen : 0), __ATOMIC_RELAXED);
        if (bytes - crilayla_reported >= (64u << 20)) {
            crilayla_reported = bytes;
            printf("CRILAYLA: %" PRIu64 " files, %" PRIu64 " MiB, %.0f ms decoding\n", crilayla_calls, bytes >> 20,
                   crilayla_ns / 1e6);
        }
    }
    return result;
}

/* Deck experiments are enabled only on known v01.04 layouts.
 * 1 selects the fast path. verify keeps the original result. */
static int deck_mode(const char *app0, const char *env, int *verify) {
    if (!env || (strcmp(env,"verify") && strcmp(env,"1")) ||
        !unicorn_known_build(app0) || unicorn_build!=UNICORN_V0104) return 0;
    *verify=!strcmp(env,"verify");
    return 1;
}
static uint32_t deck_signature(unsigned start, unsigned end) {
    uint32_t h=2166136261u;
    for (unsigned i=start;i<end;i++) h=(h^image[i])*16777619u;
    return h;
}
/* The checked prologues both start with six position-independent bytes. */
static unsigned char *deck_entry(unsigned char *stub,uintptr_t hook,unsigned at) {
    uintptr_t back=(uintptr_t)(image+at+6);
    stub[0]=0x48; stub[1]=0xb8; memcpy(stub+2,&hook,8); stub[10]=0xff; stub[11]=0xe0;
    unsigned char *original=stub+32;
    memcpy(original,image+at,6);
    memcpy(original+6,stub,12);
    memcpy(original+8,&back,8);
    return original;
}

#include "unicorn_grid_batch.h"
#include "unicorn_count_hook.h"
#include "unicorn_name_hook.h"

static void install_unicorn_cri_hook(const char *app0, Segment *segments, uint64_t count) {
    if (!unicorn_known_build(app0)) return;
    const char *stats = getenv("VW_CRILAYLA_STATS");
    crilayla_stats = stats && *stats && strcmp(stats, "0");
    const uint64_t at = unicorn_address(UNICORN_CRILAYLA_OFFSET);
    if (!mapped(segments, count, at, sizeof(unicorn_crilayla_signature)) ||
        memcmp(image + at, unicorn_crilayla_signature, sizeof(unicorn_crilayla_signature))) {
        printf("Button icons: the game's decompressor is not where v01.04 has it; PlayStation icons only\n");
        return;
    }
    /* stub: movabs rax, hook; jmp rax. trampoline: the 5 replaced bytes; movabs rax, at+5; jmp rax */
    unsigned char *stub = allocate(page_size);
    const uintptr_t hook = (uintptr_t)unicorn_cri_decompress_hook, resume = (uintptr_t)(image + at + 5);
    stub[0] = 0x48; stub[1] = 0xb8; memcpy(stub + 2, &hook, 8); stub[10] = 0xff; stub[11] = 0xe0;
    unsigned char *trampoline = stub + 64;
    memcpy(trampoline, image + at, 5);
    trampoline[5] = 0x48; trampoline[6] = 0xb8; memcpy(trampoline + 7, &resume, 8); trampoline[15] = 0xff; trampoline[16] = 0xe0;
    protect(stub, page_size, 5);
    cri_decompress = (CriDecompress)(uintptr_t)trampoline;
    if (!install_jump(at, 5, stub)) {
        printf("Button icons: hook not reachable; PlayStation icons only\n");
        return;
    }
    runtime_pad_on_button_icons(button_icons_set_style);
}

/* Unicorn Overlord: three-line story text smaller in the two-line speech bubble
 * (src/unicorn_text_wrap.h, #73). */
typedef ABI void (*BubbleSetText)(unsigned char *text_object, const unsigned char *message);
static BubbleSetText bubble_set_text;

static ABI void unicorn_bubble_set_text(unsigned char *text_object, const unsigned char *message) {
    const int lines = text_fit_enabled() ? text_bubble_lines(message, 0x100) : 1;
    if (lines < 3) {
        bubble_set_text(text_object, message);
        return;
    }
    float scale[2], fitted[2];
    memcpy(scale, text_object + 0x164, sizeof(scale));
    fitted[0] = text_bubble_scale(scale[0], lines);
    fitted[1] = text_bubble_scale(scale[1], lines);
    memcpy(text_object + 0x164, fitted, sizeof(fitted));
    bubble_set_text(text_object, message); /* lays the text out at that scale */
    memcpy(text_object + 0x164, scale, sizeof(scale));
}

static void install_unicorn_bubble_text(const char *app0, Segment *segments, uint64_t count) {
    if (!unicorn_known_build(app0)) return;
    const uint64_t call = unicorn_address(TEXT_BUBBLE_CALL), id = unicorn_address(TEXT_BUBBLE_SCALE_ID);
    const uint64_t target = unicorn_address(TEXT_BUBBLE_SET_TEXT);
    const uint64_t before = sizeof(text_bubble_call_signature) - 1;
    int32_t relative;
    if (!call || !id || !target || !mapped(segments, count, call - before, before + 5) ||
        !mapped(segments, count, id, sizeof(text_bubble_scale_signature)) ||
        memcmp(image + call - before, text_bubble_call_signature, sizeof(text_bubble_call_signature)) ||
        memcmp(image + id, text_bubble_scale_signature, sizeof(text_bubble_scale_signature)) ||
        (memcpy(&relative, image + call + 1, 4), call + 5 + (int64_t)relative != target)) {
        printf("Speech bubbles: the game differs from v01.04 here; three-line text may overflow\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    const uintptr_t hook = (uintptr_t)unicorn_bubble_set_text;
    stub[0] = 0x48; stub[1] = 0xb8; memcpy(stub + 2, &hook, 8); stub[10] = 0xff; stub[11] = 0xe0;
    protect(stub, page_size, 5);
    if (!jump_reaches(call, stub)) {
        printf("Speech bubbles: hook not reachable; three-line text may overflow\n");
        return;
    }
    bubble_set_text = (BubbleSetText)(uintptr_t)(image + target);
    relative = (int32_t)((int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + call + 5));
    memcpy(image + call + 1, &relative, 4);
}

/* Unicorn Overlord: the port's settings in the game's Options screen
 * (src/unicorn_native_settings.h). */
static void install_unicorn_native_settings(const char *app0) {
    if (!unicorn_known_build(app0)) return;
    unsigned char *code = allocate(page_size), *data = allocate(page_size);
    if (!native_settings_install(image, code, data)) {
        printf("Options: the game differs from v01.04 here; PC settings only in the Insert menu\n");
        return;
    }
    protect(code, page_size, 5);
    printf("Options: %u PC rows added to System > Options\n", native_settings.count);
    unsigned char *exit_code = allocate(page_size);
    if (!exit_game_install(image, exit_code)) {
        printf("Exit Game: the game differs from v01.04 here; quit from the Insert menu\n");
        return;
    }
    protect(exit_code, page_size, 5);
    printf("Exit Game: added to the title menu and the System menus\n");
}

/* Unicorn Overlord: the text language (text_language= in vw.ini, VW_TEXT_LANGUAGE; the menu's
 * "Text language"). After its system language query the game stores its language at 0x233e34:
 * 9 (Korean) gives 6, 10 (Traditional Chinese) 7, 11 (Simplified Chinese) 8, any other 7, and it
 * then binds that language's CPK (6 Unicorn_KO, 7 Unicorn_TW, 8 Unicorn_CN). So an English or
 * Japanese system got Chinese text. 0 binds none: the Japanese text in Unicorn.CPK. 1-5 are the
 * Western languages of the same code (Unicorn_US, FR, ES, DE, IT): their fonts are in Unicorn.CPK
 * and the game wraps their lines itself, so only the archive is missing. */
#define UNICORN_TEXT_LANGUAGE_OFFSET 0x233e34
/* lea ecx, [rax-9]; add eax, -3; mov edx, 7; cmp ecx, 3; cmovb edx, eax */
static const unsigned char unicorn_text_language_signature[] = {
    0x8d, 0x48, 0xf7, 0x83, 0xc0, 0xfd, 0xba, 0x07, 0x00, 0x00, 0x00, 0x83, 0xf9, 0x03, 0x0f, 0x42, 0xd0};

/* The game's language for a TextLanguages key (gpu/platform/vw_graphics.h), -1 for auto. */
static int unicorn_text_language_value(const char *text) {
    static const struct { const char *key; int value; } languages[] = {
        {"japanese", 0}, {"english", 1}, {"french", 2}, {"spanish", 3}, {"german", 4}, {"italian", 5},
        {"traditional_chinese", 7}, {"simplified_chinese", 8}, {"korean", 6}};
    char key[32] = "";
    while (*text == ' ' || *text == '\t') ++text;
    size_t n = 0;
    while (n + 1 < sizeof(key) && text[n] && !strchr(" \t\r\n", text[n])) { key[n] = text[n]; ++n; }
    key[n] = 0;
    for (size_t i = 0; i < sizeof(languages) / sizeof(*languages); ++i)
        if (!strcmp(key, languages[i].key)) return languages[i].value;
    return -1;
}

static int unicorn_text_language_setting(void) {
    const char *env = getenv("VW_TEXT_LANGUAGE");
    if (env && *env) return unicorn_text_language_value(env);
    const char *config = getenv("VW_CONFIG");
    FILE *f = config ? fopen(config, "r") : NULL;
    int value = -1;
    char line[256];
    while (f && fgets(line, sizeof(line), f))
        if (!strncmp(line, "text_language=", 14)) value = unicorn_text_language_value(line + 14);
    if (f) fclose(f);
    return value;
}

static void install_unicorn_text_language(const char *app0) {
    char path[4096];
    if (!unicorn_known_build(app0)) return;
    const int language = unicorn_text_language_setting();
    if (language < 0) return;
    static const char *const names[] = {"Japanese", "English", "French", "Spanish", "German", "Italian",
                                        "Korean", "Traditional Chinese", "Simplified Chinese"};
    /* The archives the game opens for languages 1-6 (a name table in the eboot, 0x140c608 in the Hong Kong 1.05 one). The Asia dump
     * has none of them: Unicorn_KO.CPK comes from a Korean dump, the others are written from
     * Switch archives in data/languages (scripts/mods.py, write_slots). */
    static const char *const archives[] = {"", "US", "FR", "ES", "DE", "IT", "KO"};
    if (language >= 1 && language <= 6) {
        FILE *f = NULL;
        for (int upper = 1; upper >= 0 && !f; --upper) {  /* matched without case by the game */
            snprintf(path, sizeof(path), "%s/Unicorn_%s.%s", app0 ? app0 : ".", archives[language],
                     upper ? "CPK" : "cpk");
            f = fopen(path, "rb");
        }
        if (!f) {
            printf("Text language: %s needs Unicorn_%s.CPK (%s), which is missing; the game's default\n",
                   names[language], archives[language],
                   language == 6 ? "from a Korean dump" : "from the Switch version, in data/languages");
            return;
        }
        fclose(f);
    }
    const uint64_t at = unicorn_address(UNICORN_TEXT_LANGUAGE_OFFSET);
    if (memcmp(image + at, unicorn_text_language_signature, sizeof(unicorn_text_language_signature))) {
        printf("Text language: the game differs from v01.04 here; the game's default\n");
        return;
    }
    /* mov edx, language; then nops up to the store */
    memset(image + at, 0x90, sizeof(unicorn_text_language_signature));
    image[at] = 0xba;
    const uint32_t value = (uint32_t)language;
    memcpy(image + at + 1, &value, 4);
    printf("Text language: %s\n", names[language]);
    if (language >= 1 && language <= 5) text_fit_disable();
}

/* Battle Preview: Exact / Imperfect (5-run average) / Hidden (ports of melisand.re, #128). */
static void install_unicorn_battle_preview(const char *app0, uint64_t image_size) {
    if (!unicorn_known_build(app0)) return;
    const uint32_t finish_off = unicorn_address(UNICORN_BATTLE_PREVIEW_FINISH_OFFSET);
    const uint32_t seed_off = unicorn_address(UNICORN_BATTLE_PREVIEW_SEED_OFFSET);
    if (!finish_off || !seed_off) return;
    unsigned char *stub = allocate(page_size);
    const int mode = vwgpu_imperfect_battle_preview();
    if (unicorn_battle_preview_patch(image, image_size, finish_off, seed_off, stub, (uint32_t)mode)) {
        const int hidden_sites = unicorn_battle_preview_patch_hide(
            image, image_size,
            unicorn_address(UNICORN_BATTLE_FORECAST_ST_OFFSET),
            unicorn_address(UNICORN_BATTLE_FORECAST_FL_OFFSET),
            unicorn_address(UNICORN_BATTLE_FORECAST_ST2_OFFSET),
            stub + 256);
        protect(stub, page_size, 5);
        vwgpu_register_battle_preview_slot(&unicorn_battle_preview_mode);
        if (mode == 1) printf("Battle preview: imperfect (5-run average, #128)\n");
        else if (mode == 2 && hidden_sites > 0) printf("Battle preview: hidden (%d UI sites, #128)\n", hidden_sites);
    }
}

/* Battle Timer Freeze: pause in-stage countdown clock (port of melisand.re, #128). */
static void install_unicorn_battle_timer(const char *app0, uint64_t image_size) {
    if (!unicorn_known_build(app0)) return;
    const uint32_t check_off = unicorn_address(UNICORN_BATTLE_TIMER_CHECK_OFFSET);
    if (!check_off) return;
    unsigned char *stub = allocate(page_size);
    const int freeze = vwgpu_battle_timer_freeze();
    if (unicorn_battle_timer_patch(image, image_size, check_off, stub, (uint32_t)freeze)) {
        protect(stub, page_size, 5);
        vwgpu_register_battle_timer_slot(&unicorn_battle_timer_freeze);
        if (freeze) printf("Battle timer: frozen (#128)\n");
    }
}

/* Unlock True Zenoiran difficulty at the New Game prompt without a cleared save (#110). */
static void install_unicorn_true_zenoiran(const char *app0, uint64_t image_size) {
    if (!unicorn_known_build(app0)) return;
    const uint32_t at = unicorn_address(UNICORN_TRUE_ZENOIRAN_OFFSET);
    uint32_t *slot = (uint32_t *)allocate(page_size);
    const int enabled = vwgpu_unlock_true_zenoiran();
    const int mode = unicorn_true_zenoiran_patch(image, image_size, at, slot, enabled);
    if (mode == 2) {
        vwgpu_register_true_zenoiran_slot(slot);
        if (enabled) printf("True Zenoiran: unlocked at New Game prompt\n");
    } else if (mode == 1) {
        printf("True Zenoiran: unlocked at New Game prompt (startup patch)\n");
    }
}

/* G3PATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"G3PATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !mapped(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !mapped(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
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
/* Restarts the game through run.py (the settings menu: a new render resolution is a patch
 * applied at start). Descriptors are closed by the exec itself (close-on-exec) so the old GPU
 * device and its memory are released before the new process opens its own. Closing them
 * before the exec raced the GPU thread, which found its device gone, failed an assertion and
 * ended the process (exit 23) instead of restarting. */
/* Ends this process and starts the command in the environment variable `name` (set by run.py). */
void runtime_restart_with(const char *name) {
    native_render_shutdown();
    fflush(NULL);
    forget_render_scale_env();
#ifdef _WIN32
    const char *command=getenv(name);
    printf("Runtime: restarting through %s\n",name);
    if (!command || !*command) { fprintf(stderr,"runtime_restart: %s is not set\n",name); _exit(1); }
    char *line=_strdup(command);
    /* No inherited handles: the new launch keeps its own log. Inheriting this process's output
     * pipe kept the old run.py reading it, so it never ended and the new one's --after wait ran
     * into its 30 s timeout (and a manual start meanwhile restored the previous options). */
    STARTUPINFOA startup={.cb=sizeof(startup)};
    PROCESS_INFORMATION process;
    if (!line || !CreateProcessA(NULL,line,NULL,NULL,FALSE,0,NULL,NULL,&startup,&process)) {
        fprintf(stderr,"runtime_restart: CreateProcess failed (%lu)\n",GetLastError()); _exit(1);
    }
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    /* The new launch waits for this process's GPU device to go away (run.py --after). */
    TerminateProcess(GetCurrentProcess(),0);
#else
    const char *command=getenv(name);
    printf("Runtime: restarting through %s\n",name);
    if (!command || !*command) { fprintf(stderr,"runtime_restart: %s is not set\n",name); _exit(1); }
    /* CLOSE_RANGE_CLOEXEC (Linux 5.11); older kernels close them here as before. */
    if (syscall(SYS_close_range, 3u, ~0u, 4u) != 0) syscall(SYS_close_range, 3u, ~0u, 0u);
    execl("/bin/sh", "sh", "-c", command, (char *)NULL);
    perror("runtime_restart: exec");
    _exit(1);
#endif
}

/* run.py sets VW_RESTART_COMMAND: the launch command line, started again (new patches). */
void runtime_restart(void) { runtime_restart_with("VW_RESTART_COMMAND"); }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
    if (argc == 2 && !strcmp(argv[1], "--gpu-device")) return gpu_device();
#ifdef _WIN32
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps), and the guest
     * TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_memory_reserve();
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0, check_imports = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *user_dir=NULL, *patch_file=NULL;
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--check-imports")) check_imports = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--check-imports] [--content-profile file] [--app0 dir] [--user dir] [--patches file] [--timeout seconds] | --vulkan-only\n", argv[0]);
        return 1;
    }
    check_cpu_features();
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"G3CONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
    }
    vwgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    if (getenv("VW_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"VW_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
    /* VW_HANG_DUMP=<seconds>: print every guest thread's location at that interval. */
    if (getenv("VW_HANG_DUMP") && atoi(getenv("VW_HANG_DUMP"))>0)
        CloseHandle(CreateThread(NULL,0,hang_dump,(void *)(uintptr_t)atoi(getenv("VW_HANG_DUMP")),0,NULL));
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    if (cpu_compat_needed()) sigaction(SIGTRAP, &sa, NULL);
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
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "G3PROBE1", 8) && memcmp(magic, "G3PROBE2", 8) && memcmp(magic,"G3PROBE3",8) && memcmp(magic,"G3PROBE4",8) && memcmp(magic,"G3PROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "G3PROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"G3PROBE5",8);
    int linked=!memcmp(magic,"G3PROBE3",8) || !memcmp(magic,"G3PROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* G3PROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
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
        if (!memcmp(magic,"G3PROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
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
    image = allocate(round_page(size));
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    if (!cpu_only) {
        char title[128]="Unknown", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        VwGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,1920,1080};
        prepare_unicorn_render_scale(app0, size);
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        if (vwgpu_init(&gpu)) fail("GPU initialization failed");
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,vwgpu_symbol_count());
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
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    if (check_imports) {
        /* Lists every import the game would stop at, without running it (needs the GPU
         * library: without --cpu-only its symbols are registered above). */
        unsigned char *checked=calloc(import_count ? import_count : 1,1);
        if (!checked) fail("allocation failed");
        uint64_t missing=0;
        for (uint64_t i=0;i<nr;++i) {
            uint64_t index=relocs[i].value;
            if (!relocs[i].kind || checked[index]) continue;
            checked[index]=1;
            if (runtime_resolve(names[index],relocs[i].kind==2) || (native_libc && bindings[index])) continue;
            printf("MISSING: %s (%s)\n",names[index],runtime_import_name(names[index]));
            ++missing;
        }
        printf("Imports: %" PRIu64 " missing\n",missing);
        fflush(NULL);
        _exit(missing ? 1 : 0); /* no destructors: GPU threads are running */
    }
    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    if (gpu_enabled) install_unicorn_render_scale();
    if (gpu_enabled) install_grid_batch(app0, segments, ns);
    if (gpu_enabled) install_count_hook(app0, segments, ns);
    if (gpu_enabled) install_name_pass(app0, segments, ns);
    install_unicorn_cri_hook(app0, segments, ns);
    install_unicorn_bubble_text(app0, segments, ns);
    if (gpu_enabled) install_unicorn_native_settings(app0);
    /* The renderer (src/native_gfx.h) hooks the game's graphics library: v01.04 only for now. */
    if (gpu_enabled) {
        if (!unicorn_known_build(app0))
            fail("this build draws only Unicorn Overlord CUSA36381 v01.04 or the Hong Kong 1.05 package");
        install_unicorn_refresh(size);
        const size_t stub_bytes = 16 * page_size;
        unsigned char *stubs = allocate(stub_bytes);
        if (!native_gfx_install(image, stubs, stub_bytes, unicorn_address)) fail("the renderer did not start (see the lines above)");
        protect(stubs, stub_bytes, 5);
    }
    install_unicorn_text_language(app0);
    const int safe_runtime = getenv("VW_SAFE_RUNTIME") && strcmp(getenv("VW_SAFE_RUNTIME"), "1") == 0;
    if (gpu_enabled && !safe_runtime) install_unicorn_true_zenoiran(app0, size);
    if (gpu_enabled && !safe_runtime) install_unicorn_battle_preview(app0, size);
    if (gpu_enabled && !safe_runtime) install_unicorn_battle_timer(app0, size);
    re_watch_start(image);
    if (unicorn_known_build(app0)) install_unicorn_mouse(image, size);
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    if (cpu_compat_needed()) {
        uint64_t *sa_a = calloc(ns, sizeof(*sa_a)), *sa_s = calloc(ns, sizeof(*sa_s)), *sa_f = calloc(ns, sizeof(*sa_f));
        unsigned char *compat_slab = allocate(round_page(CC_STUB_CAP));
        if (!sa_a || !sa_s || !sa_f || !compat_slab) fail("cpu_compat allocation failed");
        for (uint64_t i = 0; i < ns; ++i) { sa_a[i] = segments[i].address; sa_s[i] = segments[i].size; sa_f[i] = segments[i].flags; }
        cpu_compat_setup(image, (size_t)size, compat_slab, round_page(CC_STUB_CAP), sa_a, sa_s, sa_f, ns);
        free(sa_a); free(sa_s); free(sa_f);
        protect(compat_slab, round_page(CC_STUB_CAP), 7); /* RWX for lazy on-trap JIT stubs */
    }
    protect(traps, round_page((import_count + 1) * 32), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        unsigned seg_flags = (unsigned)segments[i].flags;
        if (cpu_compat_needed() && (seg_flags & 1)) seg_flags |= 2; /* allow lazy JMP rel32 patching */
        protect(image + segments[i].address, round_page(segments[i].size), seg_flags);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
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
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
