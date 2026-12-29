/* mac_audio.c -- the guest's OpenAL imports on a real OpenAL.
 *
 * The library is openal-soft, the one the Windows game ships: it has the three
 * SOFT extensions the game asks for (system_events, pause_device,
 * reopen_device) and the output-mode attribute it creates its context with.
 * Apple's OpenAL.framework has none of them; it is the fallback when no
 * openal-soft is found, and the game then runs its no-extension path. Both mix
 * on CoreAudio's own thread, so a slow frame does not interrupt what is queued.
 *
 * The library is loaded, not linked: $ISAAC_OPENAL_LIB, then the application's
 * Frameworks folder, its own folder and its rpath, then Apple's.
 *
 * Source and buffer names, enums, sizes and floats are 32 bits on both sides.
 * Devices and contexts are host pointers, so the guest holds tokens for them;
 * strings are copied into guest memory.
 *
 * openal-soft reports a changed default device on a CoreAudio thread. That
 * callback only sets a bit; the frame's isaac_audio_pump calls the guest's
 * handler, which sets the flag its audio thread answers by reopening the device.
 *
 * ISAAC_HEADLESS_AUDIO=1, or a machine where no device opens, runs upstream's
 * silent model instead (host_shims_al.c, host_audio.c). */
#include "isaac_host.h"
#include "shim_decls.h"

#include <dlfcn.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <emscripten.h>

#define ALC_EXTENSIONS_   0x1006
#define ALC_CONNECTED_    0x313
#define ALC_EVENT_FIRST   0x19D6       /* DEFAULT_DEVICE_CHANGED, DEVICE_ADDED, DEVICE_REMOVED */
#define ALC_PLAYBACK_     0x19D4       /* then ALC_CAPTURE_DEVICE_SOFT */

typedef void (*event_fn)(int event, int device_type, void *device, int len, const char *msg, void *user);

#define AL_FUNCTIONS(X) \
    X(void *, alcOpenDevice, (const char *)) \
    X(char, alcCloseDevice, (void *)) \
    X(void *, alcCreateContext, (void *, const int *)) \
    X(char, alcMakeContextCurrent, (void *)) \
    X(void, alcProcessContext, (void *)) \
    X(void, alcDestroyContext, (void *)) \
    X(const char *, alcGetString, (void *, int)) \
    X(char, alcIsExtensionPresent, (void *, const char *)) \
    X(void *, alcGetProcAddress, (void *, const char *)) \
    X(void, alcGetIntegerv, (void *, int, int, int *)) \
    X(int, alGetError, (void)) \
    X(const char *, alGetString, (int)) \
    X(void, alGenSources, (int, uint32_t *)) \
    X(void, alDeleteSources, (int, const uint32_t *)) \
    X(void, alGenBuffers, (int, uint32_t *)) \
    X(void, alDeleteBuffers, (int, const uint32_t *)) \
    X(void, alBufferData, (uint32_t, int, const void *, int, int)) \
    X(void, alSourcei, (uint32_t, int, int)) \
    X(void, alSourcef, (uint32_t, int, float)) \
    X(void, alSource3f, (uint32_t, int, float, float, float)) \
    X(void, alGetSourcei, (uint32_t, int, int *)) \
    X(void, alGetSourcef, (uint32_t, int, float *)) \
    X(void, alSourcePlay, (uint32_t)) \
    X(void, alSourceStop, (uint32_t)) \
    X(void, alSourcePause, (uint32_t)) \
    X(void, alSourceQueueBuffers, (uint32_t, int, const uint32_t *)) \
    X(void, alSourceUnqueueBuffers, (uint32_t, int, uint32_t *)) \
    X(void, alListener3f, (int, float, float, float)) \
    X(void, alListenerfv, (int, const float *))
#define DECLARE(ret, name, args) static ret (*p_##name) args;
AL_FUNCTIONS(DECLARE)

/* absent from Apple's */
static void (*p_pause)(void *), (*p_resume)(void *);
static char (*p_reopen)(void *, const char *, const int *);
static char (*p_event_control)(int, const int *, char);
static void (*p_event_callback)(event_fn, void *);

static enum { UNDECIDED, LIVE, SILENT } g_mode;
static int g_soft;                       /* openal-soft, not Apple's */
static const char *g_lib = "none";
static void *g_dev, *g_ctx;              /* the game opens one of each */
static int g_attrs[33];                  /* its context attributes, 0-terminated pairs */
static uint32_t g_cb, g_cb_user;         /* the guest's event callback */
static atomic_uint g_events;             /* bit 2 * event + device type */
static unsigned g_plays, g_uploads, g_changes, g_lost;
static uint64_t g_bytes;

#define DEV_TOKEN (ISAAC_HANDLE_BASE + 0x3a000u)
#define CTX_TOKEN (ISAAC_HANDLE_BASE + 0x3a010u)
static void *dev_of(uint32_t t) { return t == DEV_TOKEN ? g_dev : NULL; }
static void *ctx_of(uint32_t t) { return t == CTX_TOKEN ? g_ctx : NULL; }

static int load(const char *path) {
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return 0;
#define FIND(ret, name, args) \
    if (!(p_##name = (ret (*) args)dlsym(h, #name))) { \
        isaac_log("[isaac][al] %s has no %s", path, #name); dlclose(h); return 0; }
    AL_FUNCTIONS(FIND)
    g_lib = path;
    return 1;
}
static int live(void) {
    if (g_mode != UNDECIDED) return g_mode == LIVE;
    const char *e = getenv("ISAAC_HEADLESS_AUDIO");
    g_mode = SILENT;
    if (e && *e && *e != '0') {
        isaac_log("[isaac][al] ISAAC_HEADLESS_AUDIO: no sound, the silent model");
        return 0;
    }
    const char *own = getenv("ISAAC_OPENAL_LIB");
    if ((own && *own && load(own)) || load("@executable_path/../Frameworks/libopenal.1.dylib") ||
        load("@executable_path/libopenal.1.dylib") || load("@rpath/libopenal.1.dylib")) g_soft = 1;
    else if (load("/System/Library/Frameworks/OpenAL.framework/OpenAL"))
        isaac_log("[isaac][al] NO openal-soft FOUND: using Apple's OpenAL, without device-change events");
    else {
        isaac_log("[isaac][al] NO OPENAL LIBRARY (%s): no sound", dlerror());
        return 0;
    }
    if (g_soft && p_alcIsExtensionPresent(NULL, "ALC_SOFT_system_events") != 1) g_soft = 0;      /* Apple's by that name */
    p_pause = (void (*)(void *))p_alcGetProcAddress(NULL, "alcDevicePauseSOFT");
    p_resume = (void (*)(void *))p_alcGetProcAddress(NULL, "alcDeviceResumeSOFT");
    p_reopen = (char (*)(void *, const char *, const int *))p_alcGetProcAddress(NULL, "alcReopenDeviceSOFT");
    p_event_control = (char (*)(int, const int *, char))p_alcGetProcAddress(NULL, "alcEventControlSOFT");
    p_event_callback = (void (*)(event_fn, void *))p_alcGetProcAddress(NULL, "alcEventCallbackSOFT");
    g_mode = LIVE;
    return 1;
}
int isaac_mac_audio_live(void) { return g_mode == LIVE; }

/* A host string in guest memory, one block per question; a list of strings
 * ends with an empty one. */
static uint32_t guest_string(int key, const char *s, int list) {
    static struct { int key; uint32_t va, cap; } kept[16];
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    if (list) while (s[n]) n += strlen(s + n) + 1;
    n += (size_t)list;
    unsigned i = 0;
    while (i < 15u && kept[i].va && kept[i].key != key) ++i;
    if (kept[i].cap < n) {
        if (kept[i].va) isaac_guest_free(kept[i].va);
        kept[i].va = isaac_guest_alloc((uint32_t)n);
        kept[i].cap = kept[i].va ? (uint32_t)n : 0;
    }
    kept[i].key = key;
    if (!kept[i].va) return 0;
    memcpy(isaac_g(kept[i].va), s, n);
    return kept[i].va;
}
static const char *arg_text(uint32_t va, char *buf, size_t cap, const char *what) {
    return va ? isaac_guest_cstr(va, buf, cap, what) : NULL;
}
static float arg_f(const CpuState *cpu, unsigned n) {
    float f;
    uint32_t u = isaac_arg(cpu, n);
    memcpy(&f, &u, 4);
    return f;
}
/* n names at argument `at`, or NULL */
static uint32_t *arg_names(const CpuState *cpu, unsigned n_arg, unsigned at, const char *what) {
    uint32_t n = isaac_arg(cpu, n_arg), va = isaac_arg(cpu, at);
    if (n && n <= 0x10000u && va && isaac_is_guest_range(va, n * 4u)) return isaac_g(va);
    if (n) isaac_log("[isaac][al] %s: %u names at 0x%08x: refused", what, n, va);
    return NULL;
}

/* Every shim: the silent model's body unless a real device is behind it. */
#define SHIM(name) \
    void isaac_silent_##name(CpuState *restrict cpu); \
    static void live_##name(CpuState *restrict cpu); \
    void imp_openal32__##name(CpuState *restrict cpu) { \
        if (live()) live_##name(cpu); else isaac_silent_##name(cpu); } \
    static void live_##name(CpuState *restrict cpu)

/* ------------------------------------------------- device and context ---- */

SHIM(alcOpenDevice) {
    char name[256];
    g_dev = p_alcOpenDevice(arg_text(isaac_arg(cpu, 0), name, sizeof name, "alcOpenDevice"));
    if (!g_dev) {
        isaac_log("[isaac][al] NO SOUND DEVICE COULD BE OPENED: the game runs silent");
        g_mode = SILENT;
        isaac_silent_alcOpenDevice(cpu);
        return;
    }
    isaac_log("[isaac][al] %s: %s", g_lib, p_alcGetString(g_dev, g_soft ? 0x1013 : 0x1005));
    cpu->EAX = DEV_TOKEN;
}
SHIM(alcCloseDevice) {
    void *d = dev_of(isaac_arg(cpu, 0));
    cpu->EAX = d ? (uint8_t)p_alcCloseDevice(d) : 0;
    if (cpu->EAX) g_dev = NULL;
}
SHIM(alcCreateContext) {
    void *d = dev_of(isaac_arg(cpu, 0));
    uint32_t va = isaac_arg(cpu, 1);
    unsigned n = 0;
    while (va && n + 2 < 33 && isaac_is_guest_range(va, 8u) && isaac_r32(va)) {
        const int key = (int)isaac_r32(va), value = (int)isaac_r32(va + 4u);
        /* Apple's rejects the SOFT ones */
        if (g_soft || (key >= 0x1007 && key <= 0x1011)) { g_attrs[n++] = key; g_attrs[n++] = value; }
        va += 8u;
    }
    g_attrs[n] = 0;
    g_ctx = d ? p_alcCreateContext(d, g_attrs) : NULL;
    cpu->EAX = g_ctx ? CTX_TOKEN : 0;
}
SHIM(alcMakeContextCurrent) { cpu->EAX = (uint8_t)p_alcMakeContextCurrent(ctx_of(isaac_arg(cpu, 0))); }
SHIM(alcProcessContext) { void *c = ctx_of(isaac_arg(cpu, 0)); if (c) p_alcProcessContext(c); }
SHIM(alcDestroyContext) {
    void *c = ctx_of(isaac_arg(cpu, 0));
    if (c) { p_alcDestroyContext(c); g_ctx = NULL; }
}
SHIM(alcGetString) {
    void *d = dev_of(isaac_arg(cpu, 0));
    int what = (int)isaac_arg(cpu, 1);
    cpu->EAX = guest_string(what, p_alcGetString(d, what), !d && (what == 0x1005 || what == 0x1013 || what == 0x310));
}
SHIM(alcIsExtensionPresent) {
    char name[128];
    const char *s = arg_text(isaac_arg(cpu, 1), name, sizeof name, "alcIsExtensionPresent");
    cpu->EAX = s ? (uint8_t)p_alcIsExtensionPresent(dev_of(isaac_arg(cpu, 0)), s) : 0;
    isaac_log("[isaac][al] alcIsExtensionPresent(%s) -> %u", s ? s : "NULL", cpu->EAX);
}
SHIM(alcGetProcAddress) {
    static const struct { const char *name; isaac_shim_fn fn; } known[] = {
        { "alcDevicePauseSOFT", imp_openal32__alcDevicePauseSOFT },
        { "alcDeviceResumeSOFT", imp_openal32__alcDeviceResumeSOFT },
        { "alcReopenDeviceSOFT", imp_openal32__alcReopenDeviceSOFT },
        { "alcEventControlSOFT", imp_openal32__alcEventControlSOFT },
        { "alcEventCallbackSOFT", imp_openal32__alcEventCallbackSOFT },
    };
    char name[128];
    const char *s = arg_text(isaac_arg(cpu, 1), name, sizeof name, "alcGetProcAddress");
    cpu->EAX = 0;
    if (!s) return;
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; ++i)
        if (!strcmp(s, known[i].name) && p_alcGetProcAddress(dev_of(isaac_arg(cpu, 0)), s))
            cpu->EAX = isaac_native_token(known[i].name, known[i].fn, 0);
    if (!cpu->EAX) isaac_log("[isaac][al] alcGetProcAddress(%s): not available", s);
}

SHIM(alcDevicePauseSOFT) { void *d = dev_of(isaac_arg(cpu, 0)); if (d && p_pause) p_pause(d); }
SHIM(alcDeviceResumeSOFT) { void *d = dev_of(isaac_arg(cpu, 0)); if (d && p_resume) p_resume(d); }
SHIM(alcReopenDeviceSOFT) {
    char name[256];
    void *d = dev_of(isaac_arg(cpu, 0));
    const char *s = arg_text(isaac_arg(cpu, 1), name, sizeof name, "alcReopenDeviceSOFT");
    /* The game reopens with no attributes, which would drop the plain-stereo
     * mode it made its context with and turn HRTF on for headphones. */
    if (isaac_arg(cpu, 2)) isaac_log("[isaac][al] alcReopenDeviceSOFT: the context's attributes are kept");
    cpu->EAX = d && p_reopen ? (uint8_t)p_reopen(d, s, g_attrs) : 0;
    isaac_log("[isaac][al] alcReopenDeviceSOFT -> %u: %s", cpu->EAX, d ? p_alcGetString(d, 0x1013) : "no device");
}

/* CoreAudio's thread */
static void on_event(int event, int type, void *device, int len, const char *msg, void *user) {
    unsigned e = (unsigned)(event - ALC_EVENT_FIRST), t = (unsigned)(type - ALC_PLAYBACK_);
    if (e < 3u && t < 2u) atomic_fetch_or(&g_events, 1u << (e * 2u + t));
}
SHIM(alcEventCallbackSOFT) {
    g_cb = isaac_arg(cpu, 0);
    g_cb_user = isaac_arg(cpu, 1);
    if (p_event_callback) p_event_callback(g_cb ? on_event : NULL, NULL);
}
SHIM(alcEventControlSOFT) {
    uint32_t n = isaac_arg(cpu, 0), va = isaac_arg(cpu, 1);
    cpu->EAX = 0;
    if (p_event_control && n && n <= 16u && isaac_is_guest_range(va, n * 4u))
        cpu->EAX = (uint8_t)p_event_control((int)n, isaac_g(va), (char)(isaac_arg(cpu, 2) & 0xffu));
}

/* Once per frame, on the main thread: the events since the last one, and a
 * device that went away without a successor (its last output unplugged). */
int isaac_silent_send_device_event(CpuState *restrict cpu);
int isaac_al_send_device_event(CpuState *restrict cpu) {
    if (g_mode != LIVE) return g_mode == SILENT ? isaac_silent_send_device_event(cpu) : 0;
    static double next;
    const double now = emscripten_get_now();
    if (now >= next) {
        next = now + 500.0;
        int connected = 1;
        if (g_dev && p_reopen) p_alcGetIntegerv(g_dev, ALC_CONNECTED_, 1, &connected);
        if (!connected) {
            ++g_lost;
            int ok = p_reopen(g_dev, NULL, g_attrs);
            isaac_log("[isaac][al] the sound device was lost; reopening: %s", ok ? p_alcGetString(g_dev, 0x1013) : "none yet");
        }
    }
    unsigned bits = atomic_exchange(&g_events, 0u);
    if (!bits || !g_cb) return 0;
    for (unsigned i = 0; i < 6u; ++i) {
        if (!(bits & 1u << i)) continue;
        if (!i) ++g_changes;
        const uint32_t args[6] = { ALC_EVENT_FIRST + i / 2u, ALC_PLAYBACK_ + i % 2u, g_dev ? DEV_TOKEN : 0, 0, 0, g_cb_user };
        isaac_guest_callv(cpu, g_cb, 0, 6, args);
    }
    return 1;
}

/* ------------------------------------------------- sources, buffers ---- */

SHIM(alGetError) { cpu->EAX = (uint32_t)p_alGetError(); }
SHIM(alGetString) { int what = (int)isaac_arg(cpu, 0); cpu->EAX = guest_string(what, p_alGetString(what), 0); }
SHIM(alGenSources) { uint32_t *v = arg_names(cpu, 0, 1, "alGenSources"); if (v) p_alGenSources((int)isaac_arg(cpu, 0), v); }
SHIM(alDeleteSources) { uint32_t *v = arg_names(cpu, 0, 1, "alDeleteSources"); if (v) p_alDeleteSources((int)isaac_arg(cpu, 0), v); }
SHIM(alGenBuffers) { uint32_t *v = arg_names(cpu, 0, 1, "alGenBuffers"); if (v) p_alGenBuffers((int)isaac_arg(cpu, 0), v); }
SHIM(alDeleteBuffers) { uint32_t *v = arg_names(cpu, 0, 1, "alDeleteBuffers"); if (v) p_alDeleteBuffers((int)isaac_arg(cpu, 0), v); }
SHIM(alSourcei) { p_alSourcei(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), (int)isaac_arg(cpu, 2)); }
SHIM(alSourcef) { p_alSourcef(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), arg_f(cpu, 2)); }
SHIM(alSource3f) { p_alSource3f(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), arg_f(cpu, 2), arg_f(cpu, 3), arg_f(cpu, 4)); }
SHIM(alSourcePlay) { ++g_plays; p_alSourcePlay(isaac_arg(cpu, 0)); }
SHIM(alSourceStop) { p_alSourceStop(isaac_arg(cpu, 0)); }
SHIM(alSourcePause) { p_alSourcePause(isaac_arg(cpu, 0)); }
SHIM(alSourceQueueBuffers) {
    uint32_t *v = arg_names(cpu, 1, 2, "alSourceQueueBuffers");
    if (v) p_alSourceQueueBuffers(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), v);
}
SHIM(alSourceUnqueueBuffers) {
    uint32_t *v = arg_names(cpu, 1, 2, "alSourceUnqueueBuffers");
    if (v) p_alSourceUnqueueBuffers(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), v);
}
SHIM(alGetSourcei) {
    uint32_t out = isaac_arg(cpu, 2);
    if (out && isaac_is_guest_range(out, 4u)) p_alGetSourcei(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), isaac_g(out));
}
SHIM(alGetSourcef) {
    uint32_t out = isaac_arg(cpu, 2);
    if (out && isaac_is_guest_range(out, 4u)) p_alGetSourcef(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), isaac_g(out));
}
SHIM(alBufferData) {
    uint32_t n = isaac_arg(cpu, 3);
    uint32_t data = isaac_snd_lazy_source(cpu, isaac_arg(cpu, 2), n);        /* a sample not read yet is read now */
    if (n && (!data || !isaac_is_guest_range(data, n))) {
        isaac_log("[isaac][al] alBufferData: %u bytes at 0x%08x cannot be read; the sound stays silent", n, data);
        return;
    }
    ++g_uploads; g_bytes += n;
    p_alBufferData(isaac_arg(cpu, 0), (int)isaac_arg(cpu, 1), n ? isaac_g(data) : NULL, (int)n, (int)isaac_arg(cpu, 4));
}
SHIM(alListener3f) { p_alListener3f((int)isaac_arg(cpu, 0), arg_f(cpu, 1), arg_f(cpu, 2), arg_f(cpu, 3)); }
SHIM(alListenerfv) {
    int what = (int)isaac_arg(cpu, 0);
    uint32_t v = isaac_arg(cpu, 1);
    if (v && isaac_is_guest_range(v, what == 0x100F ? 24u : what == 0x100A ? 4u : 12u)) p_alListenerfv(what, isaac_g(v));
}

void isaac_silent_census(void);
void isaac_al_census(void) {
    if (g_mode != LIVE) { isaac_silent_census(); return; }
    isaac_log("[isaac][al] %s: %u plays, %u uploads (%.1f MB), %u device changes, %u device losses",
              g_lib, g_plays, g_uploads, (double)g_bytes / 1048576.0, g_changes, g_lost);
}
