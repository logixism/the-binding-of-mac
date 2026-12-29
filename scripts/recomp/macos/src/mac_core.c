/* mac_core.c -- the native process around the guest: its memory, its two
 * images, calls into it, and a fault report that speaks guest addresses. */
#include "isaac_host.h"

#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>

#include "mac_core.h"

/* ------------------------------------------------------------- clock ---- */

double emscripten_get_now(void) {
    static mach_timebase_info_data_t tb;
    static uint64_t t0;
    if (!t0) { mach_timebase_info(&tb); t0 = mach_absolute_time(); }
    return (double)(mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6;
}
void emscripten_sleep(unsigned ms) {
    struct timespec ts = { ms / 1000u, (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}
void emscripten_force_exit(int status) { exit(status); }
int emscripten_num_logical_cores(void) {
    int n = 0;
    size_t len = sizeof n;
    return sysctlbyname("hw.logicalcpu", &n, &len, NULL, 0) == 0 && n > 0 ? n : 1;
}

/* ------------------------------------------------------------ memory ---- */

/* The whole 4 GiB is reserved, so an address the guest makes up can never name
 * host memory: it faults. Pages up to the guest limit are readable, writable
 * and untouched until used; the first 4 MiB stay closed to catch null + offset. */
int isaac_mem_init(void) {
    void *p = mmap((void *)ISAAC_MEM_BASE, 1ull << 32, PROT_NONE,
                   MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        isaac_log("[isaac][mem] cannot reserve the guest address space: %s", strerror(errno));
        return 0;
    }
    if (mprotect(isaac_g(ISAAC_IMAGE_BASE), ISAAC_GUEST_LIMIT_VA - ISAAC_IMAGE_BASE,
                 PROT_READ | PROT_WRITE) != 0) {
        isaac_log("[isaac][mem] cannot open the guest address space: %s", strerror(errno));
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ images ---- */

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

/* Move a mapped image from the base it was linked for to `base`. */
static int image_relocate(uint32_t base, uint32_t size, uint32_t linked, uint32_t rva, uint32_t len) {
    const uint32_t delta = base - linked;
    if ((uint64_t)rva + len > size) return 0;
    for (uint32_t at = rva, end = rva + len; at + 8u <= end;) {
        const uint32_t page = isaac_r32(base + at), block = isaac_r32(base + at + 4u);
        if (block < 8u || block > end - at) return block == 0;
        for (uint32_t k = at + 8u; k + 2u <= at + block; k += 2u) {
            const uint32_t entry = isaac_r16(base + k), kind = entry >> 12, to = page + (entry & 0xfffu);
            if (!kind) continue;
            if (kind != 3u || (uint64_t)to + 4u > size) return 0;
            uint32_t v;
            memcpy(&v, isaac_g(base + to), 4);
            v += delta;
            memcpy(isaac_g(base + to), &v, 4);
        }
        at += block;
    }
    return 1;
}

/* Map a PE32 file's headers and sections at `base`. The build's lifted code is
 * bound to one exact file, so the link timestamp has to match. */
static int image_map(const char *path, uint32_t base, uint32_t size, uint32_t timestamp, int move) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        isaac_log("[isaac][image] cannot open %s: %s", path, strerror(errno));
        if (fd >= 0) close(fd);
        return 0;
    }
    const size_t len = (size_t)st.st_size;
    const uint8_t *f = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (f == MAP_FAILED) return 0;
    int ok = 0;
    const char *why = "it is not a 32-bit Windows image";
    const uint32_t pe = len > 0x40 ? rd32(f + 0x3c) : 0;
    if (!pe || (size_t)pe + 0xf8 > len || memcmp(f, "MZ", 2) || memcmp(f + pe, "PE\0\0", 4)) goto done;
    const uint8_t *opt = f + pe + 24;
    const unsigned nsec = rd16(f + pe + 6), opt_size = rd16(f + pe + 20);
    if (rd16(opt) != 0x10b) goto done;
    why = "it is not the version this build was made from";
    if (rd32(f + pe + 8) != timestamp || (!move && rd32(opt + 28) != base)) goto done;
    const uint32_t hdr = rd32(opt + 60);
    why = "its section table is damaged";
    if (hdr > len || hdr > size || (size_t)pe + 24 + opt_size + 40u * nsec > len) goto done;
    memcpy(isaac_g(base), f, hdr);
    for (unsigned i = 0; i < nsec; ++i) {
        const uint8_t *s = opt + opt_size + 40u * i;
        const uint32_t vsize = rd32(s + 8), rva = rd32(s + 12), rsize = rd32(s + 16), raw = rd32(s + 20);
        if (rva >= size) continue;                 /* the DRM section of an unmodified file */
        const uint32_t n = rsize < vsize ? rsize : vsize;
        if ((uint64_t)rva + vsize > size || (uint64_t)raw + n > len) goto done;
        memcpy(isaac_g(base + rva), f + raw, n);
    }
    ok = rd32(opt + 28) == base || image_relocate(base, size, rd32(opt + 28), rd32(opt + 136), rd32(opt + 140));
done:
    munmap((void *)f, len);
    if (!ok) isaac_log("[isaac][image] %s cannot be used: %s", path, why);
    return ok;
}

int isaac_image_map(const char *path, uint32_t base, uint32_t size, uint32_t timestamp) {
    return image_map(path, base, size, timestamp, 0);
}
int isaac_image_map_at(const char *path, uint32_t base, uint32_t size, uint32_t timestamp) {
    return image_map(path, base, size, timestamp, 1);
}

/* ------------------------------------------------------- guest calls ---- */

uint32_t isaac_guest_callv(const isaac_cpu *cpu, uint32_t fn, uint32_t ecx,
                           unsigned nargs, const uint32_t *args) {
    CpuState sub = *cpu;
    sub.ESP = (cpu->ESP - 0x400u) & ~0xFu;
    for (unsigned i = nargs; i-- > 0;) { sub.ESP -= 4u; isaac_w32(sub.ESP, args[i]); }
    sub.ESP -= 4u;
    isaac_w32(sub.ESP, 0u);
    sub.ECX = ecx;
    isaac_guest_call(fn, &sub);
    return sub.EAX;
}

/* ------------------------------------------------------------ faults ---- */

/* A wild guest access lands in the reserved range, so the fault address gives
 * the guest address and the host backtrace the lifted functions (sub_<va>). */
static void on_fault(int sig, siginfo_t *si, void *uc) {
    static volatile sig_atomic_t again;
    if (again) _exit(128 + sig);
    again = 1;
    char line[256];
    const uint64_t a = (uint64_t)(uintptr_t)si->si_addr;
    int n;
    if (a >= ISAAC_MEM_BASE && a < ISAAC_MEM_BASE + (1ull << 32))
        n = snprintf(line, sizeof line, "[isaac][FAULT] signal %d at guest address 0x%08x\n", sig, (uint32_t)a);
    else
        n = snprintf(line, sizeof line, "[isaac][FAULT] signal %d at host address 0x%llx\n", sig, a);
    (void)!write(2, line, (size_t)n);
    /* the backtrace starts at the return address, so the function at fault needs its own line */
    const uint64_t pc = ((ucontext_t *)uc)->uc_mcontext->__ss.__pc;
    Dl_info in;
    if (dladdr((void *)pc, &in) && in.dli_sname) {
        n = snprintf(line, sizeof line, "[isaac][FAULT] pc %s + %llu\n", in.dli_sname, pc - (uint64_t)in.dli_saddr);
        (void)!write(2, line, (size_t)n);
    }
    void *frames[64];
    backtrace_symbols_fd(frames, backtrace(frames, 64), 2);
    /* files built with RECOMP_VA on leave the last guest instructions here */
    extern volatile uint32_t recomp_va_trace[512], recomp_va_trace_idx;
    const uint32_t last = recomp_va_trace_idx;
    for (uint32_t i = last < 16u ? last : 16u; i; --i) {
        n = snprintf(line, sizeof line, "[isaac][FAULT] va 0x%08x\n", recomp_va_trace[(last - i) & 511u]);
        (void)!write(2, line, (size_t)n);
    }
    extern struct CpuState *recomp_last_cpu;
    extern void isaac_dump_trap_context(const CpuState *cpu, const char *tag);
    if (recomp_last_cpu) isaac_dump_trap_context(recomp_last_cpu, "registers at the last host call");
    signal(sig, SIG_DFL);
    raise(sig);
}

void isaac_fault_handler_install(void) {
    static uint8_t alt[256 * 1024];
    stack_t ss = { .ss_sp = alt, .ss_size = sizeof alt };
    sigaltstack(&ss, NULL);
    struct sigaction sa = { .sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK };
    sigemptyset(&sa.sa_mask);
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT };
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; ++i) sigaction(sigs[i], &sa, NULL);
}

static int g_images_ready;
int isaac_image_is_loaded(void) { return g_images_ready; }
void isaac_images_ready(void) { g_images_ready = 1; }

/* ------------------------------------------------------- lazy sounds ---- */

/* The web build detaches the PCM of sounds nobody has played, to fit a phone's
 * memory, and hooks the allocator for it (host_snd_lazy.c). Every sound is
 * resident here, so no block is ever one of its. */
uint32_t g_isaac_snd_scan_all;
void     isaac_snd_lazy_freed(uint32_t p, uint32_t n) { (void)p; (void)n; }
void     isaac_snd_lazy_release(void) {}
void     isaac_snd_lazy_report(void) {}
void     isaac_snd_verify_arm(void) {}
uint32_t isaac_snd_lazy_source(CpuState *restrict cpu, uint32_t data, uint32_t bytes) {
    (void)cpu; (void)bytes;
    return data;
}
