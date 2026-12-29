/* test_steam.cpp -- mac_steam.cpp driven the way the game drives steam_api.dll.
 *
 * Built and run by test_steam.py. With -DSTEAM_MOCK the ten steam_api functions
 * are replaced here and every interface is a recorder, so argument passing and
 * the write path are checked without Steam. Without it, `live` talks to the
 * running Steam client, read-only, with every method that changes something
 * replaced by a spy in the real interface's vtable. */
#define restrict __restrict
#include "isaac_host.h"
#include "steam_api.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <vector>

#define SHIMS(X) X(SteamInternal_SteamAPI_Init) X(SteamAPI_Shutdown) X(SteamAPI_GetHSteamUser) \
    X(SteamInternal_FindOrCreateUserInterface) X(SteamInternal_ContextInit) X(SteamAPI_RegisterCallback) \
    X(SteamAPI_UnregisterCallback) X(SteamAPI_RegisterCallResult) X(SteamAPI_UnregisterCallResult) X(SteamAPI_RunCallbacks)
#define DECLARE(s) extern "C" void imp_steam_api__##s(isaac_cpu *restrict cpu);
SHIMS(DECLARE)

static int failures;
#define CHECK(c, ...) do { if (!(c)) { ++failures; printf("FAIL %s:%d %s: ", __FILE_NAME__, __LINE__, #c); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ------------------------------------------------- the host, in brief ---- */

static std::string g_log;
static uint32_t g_brk = 0x10000000u;
static long g_live_blocks;
struct token { std::string name; isaac_shim_fn fn; unsigned bytes; };
static std::vector<token> g_tokens;

extern "C" {
void isaac_log(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    g_log += line; g_log += '\n';
    fprintf(stderr, "%s\n", line);
}
/* mac_fs.c's rule for a Workshop folder */
int isaac_fs_guest_path(const char *host, char *out, size_t cap) {
    const char *at = strstr(host, "/workshop/content/250900");
    return at && snprintf(out, cap, "C:\\workshop%s", at + 24) < (int)cap;
}
void isaac_shutdown(const char *reason) { fprintf(stderr, "shutdown: %s\n", reason); fflush(NULL); _exit(70); }
uint32_t isaac_guest_alloc(uint32_t n) { const uint32_t p = g_brk; g_brk += (n + 31u) & ~15u; ++g_live_blocks; return p; }
void isaac_guest_free(uint32_t p) { if (p) --g_live_blocks; }
uint32_t isaac_native_token(const char *name, isaac_shim_fn fn, uint16_t bytes) {
    for (size_t i = 0; i < g_tokens.size(); ++i) if (g_tokens[i].name == name) return ISAAC_NTOKEN_BASE + 16u * (uint32_t)i;
    g_tokens.push_back({ name, fn, bytes });
    return ISAAC_NTOKEN_BASE + 16u * (uint32_t)(g_tokens.size() - 1);
}
}
static token &token_at(uint32_t va) { return g_tokens.at((va - ISAAC_NTOKEN_BASE) / 16u); }

static isaac_cpu g_cpu;

/* What `push args; call fn` does, checking what the callee popped. */
static isaac_cpu call_on(const isaac_cpu &from, isaac_shim_fn fn, const char *name, unsigned pops, uint32_t ecx,
                         const std::vector<uint32_t> &args) {
    isaac_cpu c = from;
    c.ESP = (from.ESP - 0x400u) & ~15u;
    for (size_t i = args.size(); i-- > 0;) { c.ESP -= 4; isaac_w32(c.ESP, args[i]); }
    c.ESP -= 4;
    isaac_w32(c.ESP, 0x00401234u);
    c.ECX = ecx; c.EAX = c.EDX = 0xccccccccu;
    CHECK(pops == 0 || pops == 4 * args.size(), "%s pops %u, caller pushed %zu", name, pops, 4 * args.size());
    fn(&c);
    return c;
}
static isaac_cpu call_on(const isaac_cpu &from, uint32_t fn, uint32_t ecx, const std::vector<uint32_t> &args) {
    const token t = token_at(fn);
    return call_on(from, t.fn, t.name.c_str(), t.bytes, ecx, args);
}
extern "C" uint32_t isaac_guest_callv(const isaac_cpu *cpu, uint32_t fn, uint32_t ecx, unsigned n, const uint32_t *a) {
    return call_on(*cpu, fn, ecx, std::vector<uint32_t>(a, a + n)).EAX;
}
static isaac_cpu shim(isaac_shim_fn fn, const std::vector<uint32_t> &args) { return call_on(g_cpu, fn, "import", 0, 0, args); }
#define SHIM(s, ...) shim(imp_steam_api__##s, { __VA_ARGS__ })

static uint32_t guest_text(const char *s) {
    const uint32_t va = isaac_guest_alloc((uint32_t)strlen(s) + 1);
    strcpy((char *)isaac_g(va), s);
    return va;
}
static const char *text_at(uint32_t va) { return va ? (const char *)isaac_g(va) : "(null)"; }
static uint64_t r64(uint32_t va) { uint64_t v; memcpy(&v, isaac_g(va), 8); return v; }

static void host_init() {
    void *p = mmap((void *)ISAAC_MEM_BASE, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED || mprotect(isaac_g(0x400000), 0x6fc00000u, PROT_READ | PROT_WRITE)) { perror("guest"); exit(2); }
    g_cpu.ESP = ISAAC_STACK_TOP_VA - 0x1000u;
}

/* ------------------------------------------------- the game, in brief ---- */

struct iface_info { const char *name, *version; unsigned slots; };
static const iface_info IFACES[] = {
    { "ISteamUserStats", STEAMUSERSTATS_INTERFACE_VERSION, 44 }, { "ISteamRemoteStorage", STEAMREMOTESTORAGE_INTERFACE_VERSION, 59 },
    { "ISteamUGC", STEAMUGC_INTERFACE_VERSION, 94 }, { "ISteamApps", STEAMAPPS_INTERFACE_VERSION, 33 },
    { "ISteamUtils", STEAMUTILS_INTERFACE_VERSION, 39 }, { "ISteamFriends", STEAMFRIENDS_INTERFACE_VERSION, 80 },
    { "ISteamMatchmaking", STEAMMATCHMAKING_INTERFACE_VERSION, 38 }, { "ISteamUser", STEAMUSER_INTERFACE_VERSION, 33 },
    { "ISteamNetworking", STEAMNETWORKING_INTERFACE_VERSION, 22 },
};
constexpr unsigned NIFACES = sizeof IFACES / sizeof IFACES[0];
static uint32_t g_ctx[NIFACES];
static int g_inits;

/* The accessor's init function: void init(void **out), cdecl guest code. */
template <unsigned N> static void init_fn(isaac_cpu *restrict cpu) {
    ++g_inits;
    const uint32_t out = isaac_arg(cpu, 0);
    isaac_cpu c = *cpu;
    static const uint32_t version = guest_text(IFACES[N].version);
    imp_steam_api__SteamAPI_GetHSteamUser(&c);
    const isaac_cpu saved = g_cpu;
    g_cpu = c;
    const uint32_t obj = SHIM(SteamInternal_FindOrCreateUserInterface, N == 4 ? 0 : c.EAX, version).EAX;
    g_cpu = saved;
    isaac_w32(out, obj);
}
template <size_t... N> static void make_contexts(std::index_sequence<N...>) {
    (([] {
        g_ctx[N] = isaac_guest_alloc(12);
        isaac_w32(g_ctx[N], isaac_native_token((std::string("init ") + IFACES[N].name).c_str(), init_fn<N>, 0));
        isaac_w32(g_ctx[N] + 4, 0);
        isaac_w32(g_ctx[N] + 8, 0);
    }()), ...);
}
static unsigned iface_index(const char *name) {
    for (unsigned i = 0; i < NIFACES; ++i) if (!strcmp(IFACES[i].name, name)) return i;
    abort();
}
/* SteamX(): *(I **)SteamInternal_ContextInit(&ctx) */
static uint32_t accessor(const char *name) { return isaac_r32(SHIM(SteamInternal_ContextInit, g_ctx[iface_index(name)]).EAX); }

static isaac_cpu method(const char *iface, unsigned slot, const std::vector<uint32_t> &args) {
    const uint32_t obj = accessor(iface);
    if (!obj) { CHECK(obj, "%s is NULL", iface); exit(1); }
    return call_on(g_cpu, isaac_r32(isaac_r32(obj) + 4 * slot), obj, args);
}
static uint32_t lo(uint64_t v) { return (uint32_t)v; }
static uint32_t hi(uint64_t v) { return (uint32_t)(v >> 32); }

/* A guest CCallbackBase, MSVC layout: vtable { Run(void*,bool,call), Run(void*), size }. */
struct delivery { int kind; uint32_t obj; std::vector<uint8_t> data; bool failed; uint64_t call; };
static std::vector<delivery> g_deliveries;
static std::map<uint32_t, uint32_t> g_cb_size;
static std::function<void()> g_during_run;

static void cb_record(isaac_cpu *cpu, int kind) {
    const uint32_t obj = cpu->ECX, p = isaac_arg(cpu, 0);
    const uint8_t *d = (const uint8_t *)isaac_g(p);
    g_deliveries.push_back({ kind, obj, std::vector<uint8_t>(d, d + g_cb_size[obj]),
                             kind == 3 && isaac_arg(cpu, 1), kind == 3 ? (uint64_t)isaac_arg(cpu, 3) << 32 | isaac_arg(cpu, 2) : 0 });
    if (g_during_run) g_during_run();
}
static void cb_run3(isaac_cpu *restrict cpu) { cb_record(cpu, 3); }
static void cb_run1(isaac_cpu *restrict cpu) { cb_record(cpu, 1); }
static void cb_size(isaac_cpu *restrict cpu) { cpu->EAX = g_cb_size[cpu->ECX]; }
static uint32_t guest_callback(uint32_t size, int id = 0) {
    static uint32_t vt;
    if (!vt) {
        vt = isaac_guest_alloc(12);
        isaac_w32(vt, isaac_native_token("cb Run(p,fail,call)", cb_run3, 16));
        isaac_w32(vt + 4, isaac_native_token("cb Run(p)", cb_run1, 4));
        isaac_w32(vt + 8, isaac_native_token("cb size", cb_size, 0));
    }
    const uint32_t obj = isaac_guest_alloc(32);
    isaac_w32(obj, vt); isaac_w32(obj + 4, 0); isaac_w32(obj + 8, (uint32_t)id);
    g_cb_size[obj] = size;
    return obj;
}

struct field { unsigned host, guest, size; };
struct layout { const char *name; int id; uint32_t host, guest; std::vector<field> fields; };
static const std::vector<layout> LAYOUTS = {
#include "layouts.inc"
};
static const layout &layout_of(const char *name) {
    for (const layout &l : LAYOUTS) if (!strcmp(l.name, name)) return l;
    abort();
}

#ifdef STEAM_MOCK
/* ------------------------------------------------------- a mock Steam ---- */

static bool m_running = true;
static int m_inits, m_shutdowns, m_calls;
static unsigned m_slot;
static uint64_t m_args[8], m_ret;
static void *m_self;
static LeaderboardEntry_t m_entry;
static std::vector<CCallbackBase *> m_callbacks;
static std::map<SteamAPICall_t, CCallbackBase *> m_results;
static std::function<void()> m_run;

template <unsigned N> static uint64_t recorder(void *self, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,
                                               uint64_t f, uint64_t g) {
    ++m_calls; m_slot = N; m_self = self;
    const uint64_t v[] = { a, b, c, d, e, f, g };
    memcpy(m_args, v, sizeof v);
    return m_ret;
}
template <size_t... N> static constexpr auto recorders(std::index_sequence<N...>) {
    return std::array<void *, sizeof...(N)>{ (void *)recorder<(unsigned)N>... };
}
static auto m_vtable = recorders(std::make_index_sequence<96>{});
static void *m_objects[NIFACES];

extern "C" {
ESteamAPIInitResult SteamInternal_SteamAPI_Init(const char *v, SteamErrMsg *err) {
    ++m_inits;
    CHECK(v && !strcmp(v, "SteamUtils010"), "versions list");
    if (!m_running) { strcpy(*err, "not running"); return k_ESteamAPIInitResult_NoSteamClient; }
    return k_ESteamAPIInitResult_OK;
}
void SteamAPI_Shutdown() { ++m_shutdowns; }
HSteamUser SteamAPI_GetHSteamUser() { return 7; }
void *SteamInternal_FindOrCreateUserInterface(HSteamUser u, const char *v) {
    for (unsigned i = 0; i < NIFACES; ++i)
        if (!strcmp(IFACES[i].version, v)) {
            CHECK(u == (i == 4 ? 0 : 7), "%s asked with user %d", v, u);
            m_objects[i] = m_vtable.data();
            return &m_objects[i];
        }
    return nullptr;
}
void SteamAPI_RegisterCallback(CCallbackBase *cb, int id) {
    ((uint8_t *)cb)[8] |= 1;
    CHECK(cb->GetICallback() == id, "id");
    m_callbacks.push_back(cb);
}
void SteamAPI_UnregisterCallback(CCallbackBase *cb) {
    m_callbacks.erase(std::remove(m_callbacks.begin(), m_callbacks.end(), cb), m_callbacks.end());
}
void SteamAPI_RegisterCallResult(CCallbackBase *cb, SteamAPICall_t c) { m_results[c] = cb; }
void SteamAPI_UnregisterCallResult(CCallbackBase *, SteamAPICall_t c) { m_results.erase(c); }
void SteamAPI_RunCallbacks() { if (m_run) m_run(); }
}

/* The account's "version" stat, for the one call that depends on it. */
static int m_version;
static bool get_stat_int(void *self, const char *name, int32 *v) {
    if (strcmp(name, "version")) return recorder<0>(self, (uint64_t)name, (uint64_t)v, 0, 0, 0, 0, 0);
    *v = m_version;
    return true;
}
static uint32_t init() { return SHIM(SteamInternal_SteamAPI_Init, guest_text("SteamUtils010"), 0).EAX; }

/* Every bridged slot, with a distinct guest string address in each stack word:
 * each must reach the host method as a pointer, a 32-bit value or half of a
 * 64-bit one, in order, with nothing left over. */
static void test_slots() {
    const bool ro = getenv("ISAAC_STEAM_READONLY") != nullptr;
    CHECK(init() == 0, "init");
    void *slot0 = m_vtable[0];
    for (const iface_info &f : IFACES) {
        const uint32_t vt = isaac_r32(accessor(f.name));
        printf("IFACE %s %u\n", f.name, f.slots);
        for (unsigned n = 0; n < f.slots; ++n) {
            const token t = token_at(isaac_r32(vt + 4 * n));
            if (t.name == std::string(f.name) + " slot " + std::to_string(n)) continue;
            std::vector<uint32_t> w;
            for (unsigned i = 0; i < t.bytes / 4; ++i) w.push_back(guest_text(("w" + std::to_string(i)).c_str()));
            m_calls = 0; m_slot = 999; m_ret = 0;
            const size_t logged = g_log.size();
            m_vtable[0] = t.name == "ISteamUserStats::ResetAllStats" ? (void *)get_stat_int : slot0;
            method(f.name, n, w);
            const std::string line = g_log.substr(logged);
            if (ro && line.find("would call") != std::string::npos) {
                CHECK(m_calls == 0 || (t.name == "ISteamUserStats::FindOrCreateLeaderboard" && m_slot == 22),
                      "%s reached Steam", t.name.c_str());
                continue;
            }
            CHECK(m_calls == 1, "%s made %d calls", t.name.c_str(), m_calls);
            CHECK(m_self == &m_objects[iface_index(f.name)], "this");
            size_t at = 0, arg = 0;
            const bool hidden = t.name.find("GetSteamID") != std::string::npos || t.name.find("ByIndex") != std::string::npos;
            at += hidden;
            for (; at < w.size(); ++arg) {
                const uint64_t v = m_args[arg];
                const bool is_bool = v == 1;
                /* arguments the bridge answers with a buffer of its own */
                const bool is_entry = (t.name == "ISteamUserStats::GetDownloadedLeaderboardEntry" && arg == 2) ||
                                      (t.name == "ISteamUGC::GetItemInstallInfo" && (arg == 2 || arg == 3));
                if (at + 1 < w.size() && v == ((uint64_t)w[at + 1] << 32 | w[at])) at += 2;
                else if (v == (ISAAC_MEM_BASE | w[at]) || (uint32_t)v == w[at] || is_bool || is_entry) at += 1;
                else { CHECK(false, "%s argument %zu is 0x%llx, word %zu", t.name.c_str(), arg, v, at); break; }
            }
            printf("SLOT %s %u %s bytes=%u host=%u\n", f.name, n, t.name.c_str(), t.bytes, m_slot);
        }
    }
}

static void test_callback_layouts() {
    for (const layout &l : LAYOUTS)
        for (int result = 0; result < 2; ++result) {
            const uint32_t obj = guest_callback(l.guest, l.id);
            const uint64_t call = 0x1122334455667788ull;
            CCallbackBase *p;
            if (result) {
                SHIM(SteamAPI_RegisterCallResult, obj, lo(call), hi(call));
                p = m_results[call];
            } else {
                m_callbacks.clear();
                SHIM(SteamAPI_RegisterCallback, obj, (uint32_t)l.id);
                CHECK(isaac_r8(obj + 4) == 1 && isaac_r32(obj + 8) == (uint32_t)l.id, "%s flags", l.name);
                p = m_callbacks.empty() ? nullptr : m_callbacks[0];
            }
            CHECK(p, "%s not registered", l.name);
            if (!p) continue;
            CHECK(p->GetCallbackSizeBytes() == (int)l.host, "%s is %d on the host, headers say %u", l.name,
                  p->GetCallbackSizeBytes(), l.host);
            std::vector<uint8_t> h(l.host, 0xee);
            uint8_t next = 1;
            for (const field &f : l.fields) for (unsigned i = 0; i < f.size; ++i) h[f.host + i] = f.size == 1 ? 1 : next++ | 1;
            g_deliveries.clear();
            m_run = [&] { result ? p->Run(h.data(), true, call) : p->Run(h.data()); };
            SHIM(SteamAPI_RunCallbacks);
            m_run = nullptr;
            CHECK(g_deliveries.size() == 1, "%s delivered %zu times", l.name, g_deliveries.size());
            if (g_deliveries.size() != 1) continue;
            const delivery &d = g_deliveries[0];
            CHECK(d.obj == obj && d.kind == (result ? 3 : 1), "%s wrong Run", l.name);
            if (result) CHECK(d.failed && d.call == call, "%s call 0x%llx", l.name, d.call);
            for (const field &f : l.fields)
                CHECK(!memcmp(&d.data[f.guest], &h[f.host], f.size), "%s field at +%u", l.name, f.guest);
            if (!result) {
                SHIM(SteamAPI_UnregisterCallback, obj);
                CHECK(m_callbacks.empty() && isaac_r8(obj + 4) == 0, "%s unregister", l.name);
            }
            m_results.clear();
        }
}

static void test_calls() {
    /* a session: the interface is fetched once, and again after a restart */
    CHECK(accessor("ISteamUser") == 0, "NULL before init");
    m_running = false;
    CHECK(init() == 2 && accessor("ISteamUser") == 0, "Steam not running");
    m_running = true;
    g_inits = 0;
    const uint32_t err = isaac_guest_alloc(1024);
    CHECK(SHIM(SteamInternal_SteamAPI_Init, guest_text("SteamUtils010"), err).EAX == 0, "init");
    const uint32_t user = accessor("ISteamUser");
    CHECK(user && accessor("ISteamUser") == user && g_inits == 1, "%d inits", g_inits);
    SHIM(SteamAPI_Shutdown);
    CHECK(m_shutdowns == 1 && accessor("ISteamUser") == 0 && g_inits == 2, "after shutdown, %d inits", g_inits);
    CHECK(init() == 0 && accessor("ISteamUser") == user && g_inits == 3, "second session, %d inits", g_inits);
    CHECK(SHIM(SteamInternal_FindOrCreateUserInterface, 7, guest_text("SteamUser099")).EAX == 0, "unknown version");
    CHECK(g_log.find("SteamUser099, which is not bridged") != std::string::npos, "unknown version is not silent");

    /* results */
    m_ret = 0x0110000112345678ull;
    const uint32_t buf = isaac_guest_alloc(64);
    CHECK(method("ISteamUser", 2, { buf }).EAX == buf && r64(buf) == m_ret, "CSteamID return");
    isaac_cpu c = method("ISteamUserStats", 22, { guest_text("board") });
    CHECK(c.EAX == lo(m_ret) && c.EDX == hi(m_ret), "SteamAPICall_t return");

    /* strings: stable, shared, bounded */
    static char name[32] = "first";
    m_ret = (uint64_t)name;
    const uint32_t a = method("ISteamFriends", 0, {}).EAX;
    CHECK(!strcmp(text_at(a), "first") && method("ISteamFriends", 0, {}).EAX == a, "same string, same address");
    strcpy(name, "second");
    const uint32_t b = method("ISteamFriends", 0, {}).EAX;
    CHECK(b != a && !strcmp(text_at(b), "second") && !strcmp(text_at(a), "first"), "old string survives");
    const long before = g_live_blocks;
    for (int i = 0; i < 20000; ++i) { snprintf(name, sizeof name, "n%d", i); method("ISteamFriends", 0, {}); }
    CHECK(g_live_blocks - before <= 4096, "%ld strings held", g_live_blocks - before);
    m_ret = 0;
    CHECK(method("ISteamFriends", 0, {}).EAX == 0, "NULL string");

    /* LeaderboardEntry_t: 28 bytes to Steam, 32 to the game */
    m_vtable[29] = (void *)+[](void *, uint64, int, LeaderboardEntry_t *e, int32 *d, int n) -> bool {
        e->m_steamIDUser.SetFromUint64(0x0110000100000042ull);
        e->m_nGlobalRank = 3; e->m_nScore = 4; e->m_cDetails = n; e->m_hUGC = 0xaabbccddeeff0011ull; d[0] = 77;
        return true;
    };
    const uint32_t e = isaac_guest_alloc(40), d = isaac_guest_alloc(16);
    isaac_w32(e + 32, 0x5a5a5a5au);
    CHECK(method("ISteamUserStats", 29, { 1, 2, 0, e, d, 5 }).EAX == 1, "entry");
    CHECK(r64(e) == 0x0110000100000042ull && isaac_r32(e + 8) == 3 && isaac_r32(e + 12) == 4 && isaac_r32(e + 16) == 5 &&
          r64(e + 24) == 0xaabbccddeeff0011ull && isaac_r32(e + 32) == 0x5a5a5a5au && isaac_r32(d) == 77, "entry layout");

    /* a Workshop folder, under the game's name for it */
    static const char *where;
    m_vtable[77] = (void *)+[](void *, PublishedFileId_t id, uint64 *size, char *folder, uint32 cap, uint32 *time) -> bool {
        CHECK(id == 0x500000004ull, "item id");
        *size = 0x100000002ull; *time = 9;
        strlcpy(folder, where, cap);
        return true;
    };
    const uint32_t folder = isaac_guest_alloc(1024);
    where = "/Volumes/Games/steamapps/workshop/content/250900/123";
    CHECK(method("ISteamUGC", 77, { 4, 5, buf, folder, 1024, buf + 8 }).EAX == 1 && r64(buf) == 0x100000002ull &&
          isaac_r32(buf + 8) == 9 && !strcmp(text_at(folder), "C:\\workshop/123"),
          "install folder %s", text_at(folder));
    CHECK(method("ISteamUGC", 77, { 4, 5, buf, folder, 8, buf + 8 }).EAX == 0, "folder longer than the buffer");
    where = "/elsewhere/123";
    CHECK(method("ISteamUGC", 77, { 4, 5, buf, folder, 1024, buf + 8 }).EAX == 0, "folder outside the guest's directories");

    test_callback_layouts();

    /* a callback object unregistered and freed from inside its own Run */
    const layout &l = layout_of("LobbyDataUpdate_t");
    const uint32_t obj = guest_callback(l.guest);
    m_callbacks.clear();
    SHIM(SteamAPI_RegisterCallback, obj, (uint32_t)l.id);
    g_deliveries.clear();
    g_during_run = [&] { SHIM(SteamAPI_UnregisterCallback, obj); };
    m_run = [] { LobbyDataUpdate_t u{}; CCallbackBase *p = m_callbacks[0]; p->Run(&u); p->Run(&u); };
    SHIM(SteamAPI_RunCallbacks);
    m_run = nullptr; g_during_run = nullptr;
    CHECK(g_deliveries.size() == 1 && m_callbacks.empty(), "%zu deliveries after unregistering", g_deliveries.size());

    /* no conversion, or a structure of another size: said once, never delivered */
    g_log.clear();
    const uint32_t odd = guest_callback(8);
    SHIM(SteamAPI_RegisterCallback, odd, 4242);
    SHIM(SteamAPI_RegisterCallback, guest_callback(8), 4242);
    SHIM(SteamAPI_RegisterCallback, guest_callback(20), (uint32_t)layout_of("LobbyEnter_t").id);
    CHECK(m_callbacks.empty(), "registered an unknown callback");
    CHECK(g_log.find("callback 4242") != std::string::npos && g_log.find("callback 4242") == g_log.rfind("callback 4242"), "logged once");
    CHECK(g_log.find("LobbyEnter_t is 20 bytes to the game and 24 here") != std::string::npos, "size mismatch");

    /* an account that is set up is not wiped; a new one is */
    void *slot0 = m_vtable[0];
    m_vtable[0] = (void *)get_stat_int;
    m_ret = 1; m_calls = 0; m_version = 1000;
    CHECK(method("ISteamUserStats", 20, { 1 }).EAX == 0 && m_calls == 0, "ResetAllStats on an account in use");
    m_version = 0;
    CHECK(method("ISteamUserStats", 20, { 1 }).EAX == 1 && m_calls == 1 && m_slot == 20 && m_args[0] == 1, "ResetAllStats on a new account");
    m_vtable[0] = slot0;

    /* without READONLY a write reaches the right host method */
    m_ret = 1; m_calls = 0;
    CHECK(method("ISteamUserStats", 6, { guest_text("1") }).EAX == 1 && m_calls == 1 && m_slot == 6 &&
          !strcmp((const char *)m_args[0], "1"), "SetAchievement");
    CHECK(method("ISteamUserStats", 3, { guest_text("s"), 1000 }).EAX == 1 && m_slot == 2 && (int)m_args[1] == 1000, "SetStat(int32)");
    CHECK(method("ISteamUserStats", 1, { guest_text("s"), buf }).EAX == 1 && m_slot == 0 && m_args[1] == (ISAAC_MEM_BASE | buf), "GetStat(int32*)");
}

static void test_readonly() {
    CHECK(init() == 0, "init");
    m_vtable[0] = (void *)get_stat_int;
    m_ret = 0; m_calls = 0;
    struct { const char *name; unsigned slot, words; } writes[] = {
        { "ISteamUserStats", 6, 1 }, { "ISteamUserStats", 7, 1 }, { "ISteamUserStats", 3, 2 }, { "ISteamUserStats", 9, 0 },
        { "ISteamUserStats", 12, 3 }, { "ISteamUserStats", 20, 1 }, { "ISteamRemoteStorage", 0, 3 }, { "ISteamRemoteStorage", 6, 1 },
        { "ISteamFriends", 43, 2 }, { "ISteamFriends", 49, 3 }, { "ISteamMatchmaking", 16, 4 }, { "ISteamNetworking", 0, 6 } };
    for (auto &w : writes)
        CHECK(method(w.name, w.slot, std::vector<uint32_t>(w.words, guest_text("x"))).EAX == 1 && m_calls == 0,
              "%s slot %u: %d calls", w.name, w.slot, m_calls);

    /* an upload not made still answers with the game's call result */
    isaac_cpu c = method("ISteamUserStats", 30, { 0x11, 0x22, 1, 4321, 0, 0 });
    const layout &l = layout_of("LeaderboardScoreUploaded_t");
    const uint32_t obj = guest_callback(l.guest, l.id);
    SHIM(SteamAPI_RegisterCallResult, obj, c.EAX, c.EDX);
    CHECK(m_results.empty(), "an unmade call was registered with Steam");
    SHIM(SteamAPI_RunCallbacks);
    CHECK(g_deliveries.size() == 1, "%zu", g_deliveries.size());
    if (!g_deliveries.empty()) {
        const delivery &d = g_deliveries[0];
        uint64_t board; int32_t score;
        memcpy(&board, &d.data[8], 8); memcpy(&score, &d.data[16], 4);
        CHECK(d.kind == 3 && !d.failed && d.call == ((uint64_t)c.EDX << 32 | c.EAX) && d.data[0] == 1 &&
              board == 0x2200000011ull && score == 4321, "upload result");
    }
    SHIM(SteamAPI_RunCallbacks);
    CHECK(g_deliveries.size() == 1 && m_calls == 0, "delivered once");
}

static void test_off() {
    CHECK(init() == 2 && m_inits == 0, "init must fail without asking Steam");
    CHECK(SHIM(SteamAPI_GetHSteamUser).EAX == 0, "user");
    for (const iface_info &f : IFACES) CHECK(accessor(f.name) == 0, "%s", f.name);
    const uint32_t cb = guest_callback(24);
    SHIM(SteamAPI_RegisterCallback, cb, 505);
    SHIM(SteamAPI_RunCallbacks);
    SHIM(SteamAPI_UnregisterCallback, cb);
    SHIM(SteamAPI_Shutdown);
    CHECK(m_callbacks.empty() && m_shutdowns == 0, "nothing reaches Steam");
}

int main(int argc, char **argv) {
    host_init();
    make_contexts(std::make_index_sequence<NIFACES>{});
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "slots") test_slots();
    else if (mode == "calls") test_calls();
    else if (mode == "readonly") test_readonly();
    else if (mode == "off") test_off();
    else return 2;
    return failures != 0;
}

#else
/* ------------------------------------------------------- the real Steam ---- */

static int g_spied;
static const char *g_spied_name = "";
static uint64_t spy_hit(const char *name) { ++g_spied; g_spied_name = name; return 0; }

/* Replace methods of a live interface object: its vtable is copied and the
 * object pointed at the copy, for this process only. */
struct spied { unsigned slot; void *fn; };
template <class M> static unsigned host_slot(M m) {
    struct { uintptr_t offset; ptrdiff_t adjust; } p;
    static_assert(sizeof p == sizeof m);
    memcpy(&p, &m, sizeof p);
    if (!(p.adjust & 1)) abort();
    return (unsigned)(p.offset / 8);
}
static void spy_on(void *obj, unsigned slots, const std::vector<spied> &with) {
    void **old = *(void ***)obj, **copy = (void **)calloc(slots + 2, sizeof(void *));
    memcpy(copy, old - 2, (slots + 2) * sizeof(void *));
    for (const spied &s : with) copy[2 + s.slot] = s.fn;
    *(void ***)obj = copy + 2;
}
#define SPY(I, m)          spied{ host_slot(&I::m), (void *)+[](void *) -> uint64_t { return spy_hit(#I "::" #m); } }
#define SPY_AS(I, m, type) spied{ host_slot(static_cast<type>(&I::m)), (void *)+[](void *) -> uint64_t { return spy_hit(#I "::" #m); } }

template <class I> static I *real(const char *version, bool pipe_only = false) {
    return (I *)SteamInternal_FindOrCreateUserInterface(pipe_only ? 0 : SteamAPI_GetHSteamUser(), version);
}
static bool wait_for(size_t n, const char *what) {
    for (int i = 0; i < 200 && g_deliveries.size() < n; ++i) { SHIM(SteamAPI_RunCallbacks); usleep(50000); }
    CHECK(g_deliveries.size() >= n, "no %s within 10 s", what);
    return g_deliveries.size() >= n;
}

int main(int argc, char **argv) {
    const char *ro = getenv("ISAAC_STEAM_READONLY");
    if (!ro || strcmp(ro, "1")) { fprintf(stderr, "refusing to run without ISAAC_STEAM_READONLY=1\n"); return 2; }
    host_init();
    make_contexts(std::make_index_sequence<NIFACES>{});

    /* registered before init, as the game's static constructors do */
    const layout &update = layout_of("LobbyDataUpdate_t"), &list = layout_of("LobbyMatchList_t");
    const uint32_t cb = guest_callback(update.guest);
    SHIM(SteamAPI_RegisterCallback, cb, (uint32_t)update.id);

    static const char versions[] = STEAMUTILS_INTERFACE_VERSION "\0" STEAMUSER_INTERFACE_VERSION "\0"
        STEAMUSERSTATS_INTERFACE_VERSION "\0" STEAMFRIENDS_INTERFACE_VERSION "\0" STEAMAPPS_INTERFACE_VERSION "\0"
        STEAMMATCHMAKING_INTERFACE_VERSION "\0" STEAMREMOTESTORAGE_INTERFACE_VERSION "\0" STEAMUGC_INTERFACE_VERSION "\0"
        STEAMNETWORKING_INTERFACE_VERSION "\0";
    const uint32_t v = isaac_guest_alloc(sizeof versions);
    memcpy(isaac_g(v), versions, sizeof versions);
    const uint32_t r = SHIM(SteamInternal_SteamAPI_Init, v, 0).EAX;
    CHECK(r == 0, "SteamInternal_SteamAPI_Init = %u", r);
    if (r) return 1;

    ISteamUser *user = real<ISteamUser>(STEAMUSER_INTERFACE_VERSION);
    ISteamUserStats *stats = real<ISteamUserStats>(STEAMUSERSTATS_INTERFACE_VERSION);
    ISteamApps *apps = real<ISteamApps>(STEAMAPPS_INTERFACE_VERSION);
    ISteamFriends *friends = real<ISteamFriends>(STEAMFRIENDS_INTERFACE_VERSION);
    ISteamMatchmaking *mm = real<ISteamMatchmaking>(STEAMMATCHMAKING_INTERFACE_VERSION);
    ISteamRemoteStorage *cloud = real<ISteamRemoteStorage>(STEAMREMOTESTORAGE_INTERFACE_VERSION);
    CHECK(user && stats && apps && friends && mm && cloud, "interfaces");
    if (failures) return 1;

    const spied spy = SPY(ISteamUserStats, SetAchievement);
    spy_on(stats, 44, { SPY_AS(ISteamUserStats, SetStat, bool (ISteamUserStats::*)(const char *, int32)),
                        SPY_AS(ISteamUserStats, SetStat, bool (ISteamUserStats::*)(const char *, float)),
                        SPY(ISteamUserStats, UpdateAvgRateStat), spy,
                        SPY(ISteamUserStats, ClearAchievement), SPY(ISteamUserStats, StoreStats),
                        SPY(ISteamUserStats, IndicateAchievementProgress), SPY(ISteamUserStats, ResetAllStats),
                        SPY(ISteamUserStats, FindOrCreateLeaderboard), SPY(ISteamUserStats, UploadLeaderboardScore),
                        SPY(ISteamUserStats, AttachLeaderboardUGC) });
    spy_on(cloud, 59, { SPY(ISteamRemoteStorage, FileWrite), SPY(ISteamRemoteStorage, FileWriteAsync),
                        SPY(ISteamRemoteStorage, FileDelete), SPY(ISteamRemoteStorage, FileForget),
                        SPY(ISteamRemoteStorage, FileShare) });
    spy_on(friends, 80, { SPY(ISteamFriends, SetRichPresence), SPY(ISteamFriends, ClearRichPresence),
                          SPY(ISteamFriends, InviteUserToGame) });
    spy_on(mm, 38, { SPY(ISteamMatchmaking, CreateLobby), SPY(ISteamMatchmaking, JoinLobby),
                     SPY(ISteamMatchmaking, InviteUserToLobby), SPY(ISteamMatchmaking, SetLobbyData),
                     SPY(ISteamMatchmaking, SetLobbyMemberData), SPY(ISteamMatchmaking, SetLobbyType),
                     SPY(ISteamMatchmaking, SetLobbyJoinable) });

    /* identity */
    const uint32_t buf = isaac_guest_alloc(64);
    CHECK(method("ISteamUser", 2, { buf }).EAX == buf, "GetSteamID");
    const CSteamID me((uint64)r64(buf));
    CHECK(me.IsValid() && me.BIndividualAccount() && me == user->GetSteamID(), "SteamID");
    printf("SteamID valid: %d (individual account, public universe %d)\n", me.IsValid(), me.GetEUniverse() == k_EUniversePublic);
    printf("BLoggedOn: %u\n", method("ISteamUser", 1, {}).EAX);
    const char *persona = friends->GetPersonaName();
    const uint32_t p1 = method("ISteamFriends", 0, {}).EAX, p2 = method("ISteamFriends", 0, {}).EAX;
    CHECK(persona && *persona && !strcmp(text_at(p1), persona) && p1 == p2, "persona name");
    printf("persona name: %zu bytes, same as Steam's, address stable\n", strlen(text_at(p1)));
    CHECK(method("ISteamUtils", 9, {}).EAX == 250900, "GetAppID");
    const uint32_t now = method("ISteamUtils", 3, {}).EAX;
    CHECK(llabs((long long)now - (long long)time(nullptr)) < 86400, "server time %u", now);

    /* ownership */
    printf("BIsSubscribed: %d\n", apps->BIsSubscribed());
    CHECK(apps->BIsSubscribed(), "the game is not owned");
    static const struct { uint32_t app; const char *name; } dlc[] = {
        { 401920, "Afterbirth" }, { 570660, "Afterbirth+" }, { 1426300, "Repentance" }, { 3353470, "Repentance+" } };
    for (auto &d : dlc) {
        const uint32_t got = method("ISteamApps", 7, { d.app }).EAX;
        CHECK(got == (uint32_t)apps->BIsDlcInstalled(d.app), "%s", d.name);
        printf("DLC %u %-12s BIsDlcInstalled %u, BIsSubscribedApp %d\n", d.app, d.name, got, apps->BIsSubscribedApp(d.app));
    }

    /* achievements and stats */
    const uint32 n = stats->GetNumAchievements();
    unsigned unlocked = 0, differ = 0;
    std::string locked, sample;
    for (uint32 i = 0; i < n; ++i) {
        const std::string name = stats->GetAchievementName(i);
        bool want = false;
        const bool ok = stats->GetAchievement(name.c_str(), &want);
        isaac_w32(buf, 0xeeeeeeeeu);
        const uint32_t got = method("ISteamUserStats", 5, { guest_text(name.c_str()), buf }).EAX;
        differ += got != (uint32_t)ok || isaac_r32(buf) != (0xeeeeee00u | want);
        unlocked += want;
        if (!want && locked.empty()) locked = name;
        if (i < 4) sample += name + "=" + (want ? "unlocked " : "locked ");
    }
    CHECK(n > 600 && !differ, "%u achievements, %u differ", n, differ);
    printf("achievements: %u, %u unlocked; %s\n", n, unlocked, sample.c_str());
    /* the stat the game itself reads at 0x9c9b27 */
    int32 want = -1;
    const char *stat = "version";
    const bool have = stats->GetStat(stat, &want);
    isaac_w32(buf, (uint32_t)-1);
    const uint32_t got = method("ISteamUserStats", 1, { guest_text(stat), buf }).EAX;
    CHECK(got == (uint32_t)have && (int32)isaac_r32(buf) == want, "GetStat");
    printf("GetStat(\"%s\", int32*): %u, value %d\n", stat, got, (int)isaac_r32(buf));

    /* friends: CSteamID through the hidden return pointer */
    const int nf = friends->GetFriendCount(k_EFriendFlagImmediate);
    CHECK((int)method("ISteamFriends", 3, { k_EFriendFlagImmediate }).EAX == nf, "friend count");
    for (int i = 0; i < nf && i < 5; ++i) {
        method("ISteamFriends", 4, { buf, (uint32_t)i, k_EFriendFlagImmediate });
        const CSteamID f = friends->GetFriendByIndex(i, k_EFriendFlagImmediate);
        CHECK(r64(buf) == f.ConvertToUint64(), "friend %d", i);
        const uint32_t name = method("ISteamFriends", 7, { lo(r64(buf)), hi(r64(buf)) }).EAX;
        CHECK(!strcmp(text_at(name), friends->GetFriendPersonaName(f)), "friend name %d", i);
    }
    printf("friends: first %d of the list agree\n", nf < 5 ? nf : 5);
    CHECK((int)method("ISteamRemoteStorage", 13, { guest_text("no-such-file") }).EAX == 0, "FileExists");
    const uint32_t items = method("ISteamUGC", 74, {}).EAX, ids = isaac_guest_alloc(8 * items + 8), folder = isaac_guest_alloc(1024);
    CHECK(method("ISteamUGC", 75, { ids, items }).EAX == items, "GetSubscribedItems");
    unsigned installed = 0;
    for (uint32_t i = 0; i < items; ++i) {
        const uint64_t id = r64(ids + 8 * i);
        if (!(method("ISteamUGC", 76, { lo(id), hi(id) }).EAX & k_EItemStateInstalled)) continue;
        CHECK(method("ISteamUGC", 77, { lo(id), hi(id), buf, folder, 1024, buf + 8 }).EAX == 1, "item %u", i);
        CHECK(!strcmp(text_at(folder), ("C:\\workshop/" + std::to_string(id)).c_str()), "folder %s", text_at(folder));
        ++installed;
    }
    printf("Workshop: %u subscribed, %u installed, each folder under C:\\workshop\n", items, installed);

    /* a call result, then a callback: browse one lobby and ask for its data */
    const uint32_t cr = guest_callback(list.guest, list.id);
    method("ISteamMatchmaking", 9, { k_ELobbyDistanceFilterWorldwide });
    method("ISteamMatchmaking", 10, { 1 });
    const isaac_cpu call = method("ISteamMatchmaking", 4, {});
    SHIM(SteamAPI_RegisterCallResult, cr, call.EAX, call.EDX);
    uint64_t lobby = 0x0186000000000001ull;       /* a lobby that does not exist also gets an answer */
    if (wait_for(1, "LobbyMatchList_t call result")) {
        const delivery d = g_deliveries[0];
        uint32_t matching;
        memcpy(&matching, d.data.data(), 4);
        CHECK(d.obj == cr && d.kind == 3 && !d.failed && d.call == ((uint64_t)call.EDX << 32 | call.EAX), "call result");
        printf("call result LobbyMatchList_t (id %d): %u lobbies\n", list.id, matching);
        if (matching) { method("ISteamMatchmaking", 12, { buf, 0 }); lobby = r64(buf); }
    }
    g_deliveries.clear();
    CHECK(method("ISteamMatchmaking", 28, { lo(lobby), hi(lobby) }).EAX == 1, "RequestLobbyData");
    if (wait_for(1, "LobbyDataUpdate_t callback")) {
        const delivery &d = g_deliveries[0];
        uint64_t in, member;
        memcpy(&in, &d.data[0], 8); memcpy(&member, &d.data[8], 8);
        CHECK(d.obj == cb && d.kind == 1 && in == lobby && member == lobby && d.data[16] <= 1, "callback contents");
        printf("callback LobbyDataUpdate_t (id %d) delivered to the guest object, lobby matches, success=%u\n", update.id, d.data[16]);
    }

    /* writes: the game sees success, Steam sees nothing */
    const std::string target = locked.empty() ? stats->GetAchievementName(0) : locked;
    bool was = false, is = true;
    stats->GetAchievement(target.c_str(), &was);
    CHECK(method("ISteamUserStats", 6, { guest_text(target.c_str()) }).EAX == 1, "SetAchievement result");
    CHECK(method("ISteamUserStats", 3, { guest_text(stat), 1 }).EAX == 1, "SetStat result");
    CHECK(method("ISteamUserStats", 9, {}).EAX == 1, "StoreStats result");
    CHECK(method("ISteamRemoteStorage", 0, { guest_text("x"), buf, 4 }).EAX == 1, "FileWrite result");
    CHECK(method("ISteamFriends", 43, { guest_text("status"), guest_text("x") }).EAX == 1, "SetRichPresence result");
    method("ISteamMatchmaking", 13, { k_ELobbyTypePrivate, 1 });
    stats->GetAchievement(target.c_str(), &is);
    CHECK(g_spied == 0, "%d write calls reached Steam's interface, last %s", g_spied, g_spied_name);
    CHECK(is == was, "achievement %s changed", target.c_str());
    printf("read-only: SetAchievement(\"%s\") returned 1; calls that reached Steam's interface: %d; still %s\n",
           target.c_str(), g_spied, is ? "unlocked" : "locked");
    /* and the spy is what a virtual call to SetAchievement would run. The entry
     * is called here only once it is known not to be Steam's. */
    void *entry = (*(void ***)stats)[host_slot(&ISteamUserStats::SetAchievement)];
    CHECK(entry == spy.fn, "the spy is not in place");
    if (entry == spy.fn) ((uint64_t (*)(void *))entry)(stats);
    CHECK(g_spied == 1 && !strcmp(g_spied_name, "ISteamUserStats::SetAchievement"), "spy control");
    printf("spy control: SetAchievement's vtable entry is the spy (%s)\n", g_spied_name);

    SHIM(SteamAPI_UnregisterCallback, cb);
    SHIM(SteamAPI_Shutdown);
    CHECK(accessor("ISteamUser") == 0, "interface after shutdown");
    return failures != 0;
}
#endif
