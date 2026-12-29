/* mac_eos.c -- the game's Epic Online Services imports on the native SDK.
 *
 * gen_eos.py writes the marshalling: for each import, the guest's 32-bit
 * options become host structs, results and callback data become guest structs.
 * This file holds what that code runs on (handles, callbacks, memory) and the
 * calls that need more than a conversion.
 *
 * Build with the SDK headers of the version the game was built against
 * (1.18.1.2): they define the structs and ApiVersions the guest uses. A newer
 * library accepts older ApiVersions; an older one may not.
 *
 * Main thread only, except the log callback. The SDK runs every other
 * callback inside EOS_Platform_Tick, on the thread that called it.
 *
 * ISAAC_EOS=0        EOS_Platform_Create fails, so the game stays offline
 * ISAAC_EOS_TRACE=1  each call and its result; polled calls when they change
 * ISAAC_EOS_TRACE=2  the polled calls every time
 * Traces name calls and results only: arguments carry ids and credentials. */
#include "isaac_host.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "eos_sdk.h"
#include "eos_auth.h"
#include "eos_connect.h"
#include "eos_friends.h"
#include "eos_integratedplatform.h"
#include "eos_lobby.h"
#include "eos_logging.h"
#include "eos_p2p.h"
#include "eos_presence.h"
#include "eos_ui.h"
#include "eos_userinfo.h"
#include "eos_version.h"

/* The shim being served: a callback runs guest code on its stack. */
static isaac_cpu *g_cpu;
static inline isaac_cpu *eos_enter(isaac_cpu *cpu) {
    isaac_cpu *outer = g_cpu;
    g_cpu = cpu;
    return outer;
}

static inline void *HP(uint32_t va) { return va ? isaac_g(va) : NULL; }

/* Out-parameters start as this. The SDK leaves them alone on some failures,
 * and then the guest's variable has to stay as it was too. */
#define UNTOUCHED ((void *)1)

_Noreturn static void eos_fatal(const char *what) {
    isaac_log("[isaac][eos] FATAL: %s", what);
    abort();
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n);
    if (!p) eos_fatal("out of host memory");
    return p;
}

/* ------------------------------------------------------------- reports --- */

static int trace_level(void) {
    static int level = -1;
    if (level < 0) {
        const char *e = getenv("ISAAC_EOS_TRACE");
        level = e ? atoi(e) : 0;
    }
    return level;
}
static void trace_line(const char *what, const char *name, int32_t result) {
    if (result < 0) isaac_log("[isaac][eos] %s%s", what, name);
    else isaac_log("[isaac][eos] %s%s -> %s", what, name, EOS_EResult_ToString((EOS_EResult)result));
}
/* result: an EOS_EResult, or -1 for a call that does not return one. */
static inline void trace_call(const char *name, int32_t result) {
    if (trace_level() > 0) trace_line("", name, result);
}
static inline void trace_callback(const char *name, int32_t result) {
    if (trace_level() > 0) trace_line("callback ", name, result);
}
static inline void trace_poll(const char *name, int32_t result, int32_t *last) {
    if (trace_level() > 1 || (trace_level() == 1 && *last != result)) trace_line("", name, result);
    *last = result;
}
static void eos_dropped(const char *field) {
    isaac_log("[isaac][eos] %s has no macOS equivalent; ignored", field);
}
static void eos_old_struct(const char *name, int32_t version) {
    static uint32_t reported;
    if (reported++ < 32u)
        isaac_log("[isaac][eos] the SDK returned %s version %d, older than the game's: "
                  "its newest fields are garbage", name, version);
}

/* -------------------------------------------------------------- memory --- */

/* Host copies of nested option structs, for the duration of one call. */
struct arena_big { struct arena_big *next; _Alignas(16) uint8_t mem[]; };
struct arena { size_t used; struct arena_big *big; _Alignas(16) uint8_t buf[1024]; };

static void *arena_take(struct arena *a, uint32_t count, size_t size) {
    const size_t n = ((size_t)count * size + 15u) & ~(size_t)15u;
    if (n <= sizeof a->buf - a->used) {
        void *p = a->buf + a->used;
        a->used += n;
        return p;
    }
    struct arena_big *b = xrealloc(NULL, sizeof *b + n);
    b->next = a->big;
    a->big = b;
    return b->mem;
}
static inline void arena_free(struct arena *a) {
    for (struct arena_big *b = a->big, *next; b; b = next) { next = b->next; free(b); }
}

/* One guest allocation holding a struct and everything it points to; the
 * struct comes first, so its address frees the whole. */
struct block { uint8_t *at, *end; };
#define A8(n) (((size_t)(n) + 7u) & ~(size_t)7u)

static struct block block_new(size_t n) {
    if (!pthread_main_np()) eos_fatal("the SDK ran a callback off the main thread");
    const uint32_t va = n < ISAAC_HEAP_SIZE ? isaac_guest_alloc((uint32_t)n) : 0;
    if (!va) eos_fatal("out of guest memory");
    uint8_t *p = isaac_g(va);
    return (struct block){ p, p + n };
}
static void *block_take(struct block *b, size_t n) {
    void *p = b->at;
    if (A8(n) > (size_t)(b->end - b->at)) eos_fatal("a guest copy outgrew its measured size");
    b->at += A8(n);
    return p;
}
static uint32_t put_bytes(struct block *b, const void *src, size_t n) {
    return src ? isaac_va(memcpy(block_take(b, n), src, n)) : 0;
}
static size_t str_size(const char *s) { return s ? A8(strlen(s) + 1u) : 0; }
static uint32_t put_str(struct block *b, const char *s) {
    return s ? put_bytes(b, s, strlen(s) + 1u) : 0;
}

/* Strings the SDK never frees (result names): one guest copy each. */
static uint32_t static_string(const char *s) {
    static struct { const char *host; uint32_t guest; } *seen;
    static unsigned n;
    if (!s) return 0;
    for (unsigned i = 0; i < n; ++i)
        if (seen[i].host == s) return seen[i].guest;
    struct block b = block_new(str_size(s));
    seen = xrealloc(seen, (n + 1u) * sizeof *seen);
    seen[n].host = s;
    return seen[n++].guest = put_str(&b, s);
}

/* ------------------------------------------------------------- handles --- */

/* Guest handle: 0xE, 12 bits of generation, 16 bits of slot. No guest memory
 * is up there. One host pointer of one kind has one guest handle while it
 * lives, because the game compares ids by value. A released slot changes
 * generation, so a handle kept too long names nothing instead of whatever took
 * its place. */
static int handle_kind_is_interface(unsigned kind);
static const char *handle_kind_name(unsigned kind);

struct handle { void *host; uint32_t refs; int32_t next; uint16_t gen; uint8_t kind; };
#define HANDLE_MAX 65536
static struct handle *g_handles;
static int32_t g_handle_n, g_handle_cap, g_handle_free = -1;
static int32_t g_handle_bucket[1024];      /* slot + 1 */

static int32_t *handle_bucket(unsigned kind, const void *host) {
    const uint64_t h = ((uint64_t)(uintptr_t)host ^ kind) * 0x9E3779B97F4A7C15ull;
    return &g_handle_bucket[h >> 54];
}
static uint32_t handle_name(int32_t slot) {
    return 0xE0000000u | (uint32_t)g_handles[slot].gen << 16 | (uint32_t)slot;
}
static int32_t handle_slot(unsigned kind, void *host) {
    int32_t *head = handle_bucket(kind, host);
    for (int32_t i = *head - 1; i >= 0; i = g_handles[i].next)
        if (g_handles[i].host == host && g_handles[i].kind == kind) return i;
    int32_t i = g_handle_free;
    if (i >= 0) {
        g_handle_free = g_handles[i].next;
    } else {
        if (g_handle_n == HANDLE_MAX) eos_fatal("65536 EOS handles are live");
        if (g_handle_n == g_handle_cap) {
            g_handle_cap = g_handle_cap ? g_handle_cap * 2 : 256;
            g_handles = xrealloc(g_handles, (size_t)g_handle_cap * sizeof *g_handles);
        }
        i = g_handle_n++;
        g_handles[i].gen = 0;
    }
    g_handles[i].host = host;
    g_handles[i].kind = (uint8_t)kind;
    g_handles[i].refs = 0;
    g_handles[i].next = *head - 1;
    *head = i + 1;
    return i;
}
static uint32_t handle_guest(unsigned kind, void *host) {
    return host ? handle_name(handle_slot(kind, host)) : 0;
}
/* For a handle the guest has to release. */
static uint32_t handle_acquire(unsigned kind, void *host) {
    if (!host) return 0;
    const int32_t i = handle_slot(kind, host);
    ++g_handles[i].refs;
    return handle_name(i);
}
static void *handle_host(unsigned kind, uint32_t guest) {
    if (!guest) return NULL;
    const int32_t i = (int32_t)(guest & 0xffffu);
    if (i < g_handle_n && g_handles[i].host && g_handles[i].kind == kind && handle_name(i) == guest)
        return g_handles[i].host;
    static uint32_t reported;
    if (reported++ < 32u)
        isaac_log("[isaac][eos] the game passed a dead or foreign %s; the SDK gets NULL",
                  handle_kind_name(kind));
    return NULL;
}
static void handle_drop(int32_t i) {
    int32_t *link = handle_bucket(g_handles[i].kind, g_handles[i].host);
    if (*link == i + 1) {
        *link = g_handles[i].next + 1;
    } else {
        int32_t p = *link - 1;
        while (g_handles[p].next != i) p = g_handles[p].next;
        g_handles[p].next = g_handles[i].next;
    }
    g_handles[i].host = NULL;
    g_handles[i].gen = (g_handles[i].gen + 1u) & 0xfffu;
    g_handles[i].next = g_handle_free;
    g_handle_free = i;
}
static void *handle_release(unsigned kind, uint32_t guest) {
    void *host = handle_host(kind, guest);
    if (host) {
        const int32_t i = (int32_t)(guest & 0xffffu);
        if (g_handles[i].refs <= 1u) handle_drop(i);
        else --g_handles[i].refs;
    }
    return host;
}
/* The interfaces die with the platform. Ids, lobby details and the rest are
 * their own objects and last until they are released or the SDK shuts down. */
static void handles_forget(int interfaces_only) {
    for (int32_t i = 0; i < g_handle_n; ++i)
        if (g_handles[i].host && (!interfaces_only || handle_kind_is_interface(g_handles[i].kind)))
            handle_drop(i);
}

/* ----------------------------------------------------------- callbacks --- */

/* The SDK's ClientData. A completion's record goes once its result is final;
 * a notification's lives until it is removed or the platform is released. */
struct callback {
    struct callback *next, **link;
    const char *notify;          /* the AddNotify function, or NULL */
    uint64_t id;
    uint32_t fn, client_data;
};
static struct callback *g_callbacks;

static struct callback *callback_new(const char *notify, uint32_t fn, uint32_t client_data) {
    if (!fn) return NULL;
    struct callback *r = xrealloc(NULL, sizeof *r);
    *r = (struct callback){ .next = g_callbacks, .link = &g_callbacks, .notify = notify,
                            .fn = fn, .client_data = client_data };
    if (r->next) r->next->link = &r->next;
    return g_callbacks = r;
}
static void callback_free(struct callback *r) {
    *r->link = r->next;
    if (r->next) r->next->link = r->link;
    free(r);
}
static void callback_id(struct callback *r, uint64_t id) {
    if (!r) return;
    r->id = id;
    if (id == EOS_INVALID_NOTIFICATIONID) callback_free(r);
}
static void callback_remove(const char *notify, uint64_t id) {
    for (struct callback *r = g_callbacks; r; r = r->next)
        if (r->notify && r->id == id && !strcmp(r->notify, notify)) { callback_free(r); return; }
}
static void call_guest(uint32_t fn, uint32_t arg) {
    if (!g_cpu) eos_fatal("the SDK ran a callback outside an EOS call");
    isaac_guest_callv(g_cpu, fn, 0, 1, &arg);
}

#include "eos_shims.inc"

static const char *handle_kind_name(unsigned kind) { return k_kind_name[kind]; }
static int handle_kind_is_interface(unsigned kind) {
    switch (kind) {
    case K_EOS_HPlatform: case K_EOS_HAuth: case K_EOS_HConnect: case K_EOS_HFriends:
    case K_EOS_HIntegratedPlatform: case K_EOS_HLobby: case K_EOS_HP2P: case K_EOS_HPresence:
    case K_EOS_HUI: case K_EOS_HUserInfo:
        return 1;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------- logging --- */

/* The SDK logs from its own threads too, so messages wait for the next Tick. */
struct log_line { struct log_line *next; int32_t level; uint32_t message_at; char text[]; };
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static struct log_line *g_log_head, **g_log_tail = &g_log_head;
static uint32_t g_log_n, g_log_lost;
static uint32_t g_log_fn;                  /* main thread */
#define LOG_QUEUE_MAX 4096u

static void EOS_CALL on_log(const EOS_LogMessage *m) {
    const char *category = m->Category ? m->Category : "", *message = m->Message ? m->Message : "";
    const size_t c = strlen(category) + 1u, n = strlen(message) + 1u;
    struct log_line *l = malloc(sizeof *l + c + n);
    if (l) {
        l->next = NULL;
        l->level = (int32_t)m->Level;
        l->message_at = (uint32_t)c;
        memcpy(l->text, category, c);
        memcpy(l->text + c, message, n);
    }
    pthread_mutex_lock(&g_log_lock);
    const int keep = l && g_log_n < LOG_QUEUE_MAX;
    if (keep) {
        *g_log_tail = l;
        g_log_tail = &l->next;
        ++g_log_n;
    } else {
        ++g_log_lost;
    }
    pthread_mutex_unlock(&g_log_lock);
    if (!keep) free(l);
}

static void log_drain(void) {
    pthread_mutex_lock(&g_log_lock);
    struct log_line *l = g_log_head;
    const uint32_t lost = g_log_lost;
    g_log_head = NULL;
    g_log_tail = &g_log_head;
    g_log_n = g_log_lost = 0;
    pthread_mutex_unlock(&g_log_lock);
    if (lost) isaac_log("[isaac][eos] %u SDK log messages were lost: nothing drained them", lost);
    for (struct log_line *next; l; l = next) {
        next = l->next;
        if (g_log_fn) {
            const char *message = l->text + l->message_at;
            struct block b = block_new(A8(sizeof(G_EOS_LogMessage)) + str_size(l->text) + str_size(message));
            G_EOS_LogMessage *g = block_take(&b, sizeof *g);
            g->Category = put_str(&b, l->text);
            g->Message = put_str(&b, message);
            g->Level = (uint32_t)l->level;
            call_guest(g_log_fn, isaac_va(g));
            isaac_guest_free(isaac_va(g));
        }
        free(l);
    }
}

void imp_eossdk_win32_shipping___EOS_Logging_SetCallback_4(CpuState *restrict cpu) {
    isaac_cpu *const outer = eos_enter(cpu);
    log_drain();                           /* what is waiting belongs to the old one */
    g_log_fn = isaac_arg(cpu, 0);
    const EOS_EResult ret = EOS_Logging_SetCallback(g_log_fn ? on_log : NULL);
    cpu->EAX = (uint32_t)ret;
    trace_call("EOS_Logging_SetCallback", (int32_t)ret);
    g_cpu = outer;
}

/* ------------------------------------------------- start-up, shutdown --- */

void imp_eossdk_win32_shipping___EOS_Initialize_4(CpuState *restrict cpu) {
    isaac_cpu *const outer = eos_enter(cpu);
    const uint32_t va = isaac_arg(cpu, 0);
    int v[3] = { 0, 0, 0 };
    const char *version = EOS_GetVersion();
    sscanf(version, "%d.%d.%d", &v[0], &v[1], &v[2]);
    if (v[0] * 1000000 + v[1] * 1000 + v[2] <
        EOS_MAJOR_VERSION * 1000000 + EOS_MINOR_VERSION * 1000 + EOS_PATCH_VERSION)
        isaac_log("[isaac][eos] WARNING: libEOSSDK-Mac-Shipping.dylib is %s, older than the %d.%d.%d "
                  "the game uses; online play may fail with EOS_IncompatibleVersion",
                  version, EOS_MAJOR_VERSION, EOS_MINOR_VERSION, EOS_PATCH_VERSION);
    EOS_InitializeOptions o;
    struct arena a; a.used = 0; a.big = NULL;
    if (va) {
        G_EOS_InitializeOptions g;
        memcpy(&g, isaac_g(va), sizeof g);
        g2h_EOS_InitializeOptions(&o, &g, &a);      /* drops the allocators */
    }
    const EOS_EResult ret = EOS_Initialize(va ? &o : NULL);
    arena_free(&a);
    cpu->EAX = (uint32_t)ret;
    trace_call("EOS_Initialize", (int32_t)ret);
    g_cpu = outer;
}

void imp_eossdk_win32_shipping___EOS_Shutdown_0(CpuState *restrict cpu) {
    isaac_cpu *const outer = eos_enter(cpu);
    const EOS_EResult ret = EOS_Shutdown();
    log_drain();
    if (ret == EOS_Success) {
        g_log_fn = 0;
        handles_forget(0);
        while (g_callbacks) callback_free(g_callbacks);
    }
    cpu->EAX = (uint32_t)ret;
    trace_call("EOS_Shutdown", (int32_t)ret);
    g_cpu = outer;
}

/* The game loads and starts Steam itself (EOS_IPMF_LibraryManagedByApplication),
 * so the SDK takes only the library's file name and opens it with dlopen, which
 * searches the executable's LC_RPATHs. That has to find the copy the game's
 * Steam calls go to: a second one would not be initialised. */
static const char *steam_library_name(void) {
    static const char fallback[] = "libsteam_api.dylib";
    const char *path = getenv("ISAAC_STEAM_DYLIB");
    const char *slash = path ? strrchr(path, '/') : NULL;
    const char *name = slash ? slash + 1 : path;
    if (!name || !*name) name = fallback;
    void *found = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
    if (!found)
        isaac_log("[isaac][eos] dlopen(\"%s\") finds nothing, so EOS will run without Steam: "
                  "link the executable with an rpath to its directory", name);
    else if (slash && dlopen(path, RTLD_LAZY | RTLD_LOCAL) != found)
        isaac_log("[isaac][eos] dlopen(\"%s\") does not find ISAAC_STEAM_DYLIB but another copy: "
                  "EOS will not see the running Steam session", name);
    return name;
}

void imp_eossdk_win32_shipping___EOS_IntegratedPlatformOptionsContainer_Add_8(CpuState *restrict cpu) {
    isaac_cpu *const outer = eos_enter(cpu);
    const uint32_t va = isaac_arg(cpu, 1);
    EOS_IntegratedPlatformOptionsContainer_AddOptions add = { 0 };
    EOS_IntegratedPlatform_Options o;
    EOS_IntegratedPlatform_Steam_Options steam;
    if (va) {
        G_EOS_IntegratedPlatformOptionsContainer_AddOptions gadd;
        memcpy(&gadd, isaac_g(va), sizeof gadd);
        add.ApiVersion = gadd.ApiVersion;
        if (gadd.Options) {
            G_EOS_IntegratedPlatform_Options g;
            memcpy(&g, isaac_g(gadd.Options), sizeof g);
            o = (EOS_IntegratedPlatform_Options){
                .ApiVersion = g.ApiVersion, .Type = HP(g.Type),
                .Flags = (EOS_EIntegratedPlatformManagementFlags)g.Flags };
            add.Options = &o;
            if (g.InitOptions && o.Type && !strcmp(o.Type, EOS_IPT_Steam)) {
                G_EOS_IntegratedPlatform_Steam_Options gs;
                memcpy(&gs, isaac_g(g.InitOptions), sizeof gs);
                g2h_EOS_IntegratedPlatform_Steam_Options(&steam, &gs, NULL);
                if (!(g.Flags & EOS_IPMF_LibraryManagedByApplication))
                    isaac_log("[isaac][eos] the game asks the SDK to manage Steam; only "
                              "LibraryManagedByApplication is supported here");
                steam.OverrideLibraryPath = steam_library_name();
                o.InitOptions = &steam;
            } else if (g.InitOptions) {
                eos_dropped("EOS_IntegratedPlatform_Options.InitOptions");
            }
        }
    }
    const EOS_EResult ret = EOS_IntegratedPlatformOptionsContainer_Add(
        (EOS_HIntegratedPlatformOptionsContainer)handle_host(K_EOS_HIntegratedPlatformOptionsContainer,
                                                             isaac_arg(cpu, 0)),
        va ? &add : NULL);
    cpu->EAX = (uint32_t)ret;
    trace_call("EOS_IntegratedPlatformOptionsContainer_Add", (int32_t)ret);
    g_cpu = outer;
}

/* The game passes GetTempPathA's result, a path only the guest understands. */
static const char *cache_directory(void) {
    static char path[1024];
    const size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, path, sizeof path);
    static const char leaf[] = "isaac-eos";
    if (!n || n + sizeof leaf > sizeof path) return "/tmp/isaac-eos";
    memcpy(path + n - 1u, leaf, sizeof leaf);
    return path;
}

void imp_eossdk_win32_shipping___EOS_Platform_Create_4(CpuState *restrict cpu) {
    const char *on = getenv("ISAAC_EOS");
    if (on && !strcmp(on, "0")) {
        isaac_log("[isaac][eos] ISAAC_EOS=0: EOS_Platform_Create returns NULL, online play is off");
        cpu->EAX = 0;
        return;
    }
    isaac_cpu *const outer = eos_enter(cpu);
    const uint32_t va = isaac_arg(cpu, 0);
    EOS_Platform_Options o;
    struct arena a; a.used = 0; a.big = NULL;
    if (va) {
        G_EOS_Platform_Options g;
        memcpy(&g, isaac_g(va), sizeof g);
        g2h_EOS_Platform_Options(&o, &g, &a);
        if (o.CacheDirectory) o.CacheDirectory = cache_directory();
        /* The game sets either "no overlay" or "overlay on OpenGL". The SDK's
         * overlay is Windows-only, so both come down to the first. */
        o.Flags &= ~(uint64_t)(EOS_PF_WINDOWS_ENABLE_OVERLAY_D3D9 | EOS_PF_WINDOWS_ENABLE_OVERLAY_D3D10 |
                               EOS_PF_WINDOWS_ENABLE_OVERLAY_OPENGL);
        o.Flags |= EOS_PF_DISABLE_OVERLAY;
    }
    EOS_HPlatform platform = EOS_Platform_Create(va ? &o : NULL);
    arena_free(&a);
    log_drain();
    if (!platform) isaac_log("[isaac][eos] EOS_Platform_Create failed; the game stays offline");
    cpu->EAX = handle_guest(K_EOS_HPlatform, platform);
    trace_call("EOS_Platform_Create", -1);
    g_cpu = outer;
}

void imp_eossdk_win32_shipping___EOS_Platform_Release_4(CpuState *restrict cpu) {
    isaac_cpu *const outer = eos_enter(cpu);
    EOS_HPlatform platform = handle_host(K_EOS_HPlatform, isaac_arg(cpu, 0));
    if (platform) {
        EOS_Platform_Release(platform);
        log_drain();
        handles_forget(1);
        while (g_callbacks) callback_free(g_callbacks);
    }
    trace_call("EOS_Platform_Release", -1);
    g_cpu = outer;
}

void imp_eossdk_win32_shipping___EOS_Platform_Tick_4(CpuState *restrict cpu) {
    if (!isaac_arg(cpu, 0)) return;            /* no platform: the game ticks anyway, and the SDK would print a complaint each time */
    isaac_cpu *const outer = eos_enter(cpu);
    EOS_Platform_Tick((EOS_HPlatform)handle_host(K_EOS_HPlatform, isaac_arg(cpu, 0)));
    log_drain();
    static int32_t last = INT32_MIN;
    trace_poll("EOS_Platform_Tick", -1, &last);
    g_cpu = outer;
}
