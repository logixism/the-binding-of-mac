/* mac_steam.cpp -- the game's steam_api.dll, answered by the macOS Steam client.
 *
 * The game reaches Steam in two ways: ten imports, and C++ interface pointers
 * whose vtables it calls directly. Both are 32-bit MSVC on the guest side and
 * 64-bit Itanium on ours, so every interface the game asks for gets a guest
 * object whose vtable slots are native tokens, and each used slot reads its
 * arguments off the guest stack and makes the same call on the real interface.
 *
 * THE SLOT NUMBERS ARE MSVC'S. MSVC emits a group of overloaded virtuals in
 * reverse declaration order (GetStat(float*) is slot 0, GetStat(int32*) slot
 * 1); the host compiler does not, which is why the tables name the overload and
 * let it find its own slot. tests/test_steam.py derives the numbers, the
 * argument sizes and the structure layouts from the SDK headers with an MSVC
 * target, recovers the game's call sites from the exe, and checks this file.
 *
 * STRUCTURES. Steam packs callback structures to 8 on Windows and to 4 on
 * macOS. win:: holds the Windows layouts; CALLBACKS converts field by field.
 *
 * ENVIRONMENT
 *   ISAAC_STEAM=0            the game sees a machine without Steam.
 *   ISAAC_STEAM_READONLY=1   nothing that changes the account, its cloud files,
 *                            or what other people see reaches Steam. Such calls
 *                            log what they would do and report success; lobbies
 *                            cannot be created or joined and report failure.
 *
 * Main thread only, like all guest code. */
#define restrict __restrict
#include "isaac_host.h"
extern "C" {
#include "mac_platform.h"
}

#include "steam_api.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

static_assert(sizeof(CSteamID) == 8 && sizeof(CGameID) == 8, "steam ids are 8 bytes");

namespace {

/* ------------------------------------------------------------- state ---- */

bool     g_up;            /* SteamAPI_Init succeeded and was not shut down      */
uint32_t g_session;       /* the counter SteamInternal_ContextInit compares     */
const isaac_cpu *g_cpu;   /* the RunCallbacks call being served, if any         */

bool env_is(const char *name, const char *value) {
    const char *e = getenv(name);
    return e && !strcmp(e, value);
}
bool steam_wanted() { static const bool on = !env_is("ISAAC_STEAM", "0"); return on; }
bool readonly()     { static const bool on = env_is("ISAAC_STEAM_READONLY", "1"); return on; }

/* The real interface behind each guest object. */
template <class I> I *g_real;

/* ----------------------------------------------------------- strings ---- */

/* A string Steam returned, copied to guest memory. Equal strings share a copy,
 * so asking every frame costs nothing; the oldest of 4096 distinct ones goes
 * first, long after any caller is done with it. */
uint32_t guest_string(const char *s) {
    if (!s) return 0;
    struct entry { std::string text; uint32_t va; };
    static std::list<entry> order;
    static std::unordered_map<std::string, std::list<entry>::iterator> by_text;
    std::string key(s);
    auto hit = by_text.find(key);
    if (hit != by_text.end()) {
        order.splice(order.begin(), order, hit->second);
        return hit->second->va;
    }
    const uint32_t n = (uint32_t)key.size() + 1u;
    const uint32_t va = isaac_guest_alloc(n);
    if (!va) return 0;
    memcpy(isaac_g(va), s, n);
    if (order.size() >= 4096) {
        isaac_guest_free(order.back().va);
        by_text.erase(order.back().text);
        order.pop_back();
    }
    order.push_front({ key, va });
    by_text.emplace(std::move(key), order.begin());
    return va;
}

/* --------------------------------------------- the Windows structures ---- */

namespace win {
#pragma pack(push, 8)
struct LeaderboardEntry_t { uint32_t user[2]; int32_t rank, score, details; uint64_t ugc; };

struct GetTicketForWebApiResponse_t { uint32_t ticket; int32_t result, size; uint8_t data[2560]; };
struct PersonaStateChange_t { uint64_t user; int32_t flags; };
struct GameLobbyJoinRequested_t { uint64_t lobby, from; };
struct GameRichPresenceJoinRequested_t { uint64_t from; char connect[256]; };
struct LobbyEnter_t { uint64_t lobby; uint32_t permissions; uint8_t locked; uint32_t response; };
struct LobbyDataUpdate_t { uint64_t lobby, member; uint8_t success; };
struct LobbyChatUpdate_t { uint64_t lobby, changed, by; uint32_t state; };
struct LobbyMatchList_t { uint32_t matching; };
struct LobbyCreated_t { int32_t result; uint64_t lobby; };
struct LeaderboardFindResult_t { uint64_t board; uint8_t found; };
struct LeaderboardScoresDownloaded_t { uint64_t board, entries; int32_t count; };
struct LeaderboardScoreUploaded_t { uint8_t success; uint64_t board; int32_t score; uint8_t changed; int32_t rank, previous; };
struct LeaderboardUGCSet_t { int32_t result; uint64_t board; };
struct RemoteStorageFileShareResult_t { int32_t result; uint64_t file; char name[260]; };
struct RemoteStorageDownloadUGCResult_t { int32_t result; uint64_t file; uint32_t app; int32_t size; char name[260]; uint64_t owner; };
#pragma pack(pop)
}

static_assert(sizeof(win::LeaderboardEntry_t) == 32 && offsetof(win::LeaderboardEntry_t, ugc) == 24, "");
/* The same bytes under either packing, so the guest's is handed to Steam as is. */
static_assert(sizeof(FriendGameInfo_t) == 24 && offsetof(FriendGameInfo_t, m_steamIDLobby) == 16, "");

struct callback_def {
    int         id;
    const char *name;
    uint32_t    host_size, guest_size;
    void      (*convert)(const void *host, void *guest);
};

#define CALLBACK(T, size, ...)                                                     \
    { T::k_iCallback, #T, sizeof(T), sizeof(win::T), [](const void *h_, void *g_) { \
        static_assert(sizeof(win::T) == size, #T);                                  \
        const T &h = *static_cast<const T *>(h_);                                   \
        win::T &g = *static_cast<win::T *>(g_);                                     \
        __VA_ARGS__ } }

/* Every callback and call result the game registers for. The sizes are what the
 * game's own GetCallbackSizeBytes returns. */
const callback_def CALLBACKS[] = {
    CALLBACK(GetTicketForWebApiResponse_t, 2572,
        g.ticket = h.m_hAuthTicket; g.result = h.m_eResult; g.size = h.m_cubTicket;
        memcpy(g.data, h.m_rgubTicket, sizeof g.data);),
    CALLBACK(PersonaStateChange_t, 16, g.user = h.m_ulSteamID; g.flags = h.m_nChangeFlags;),
    CALLBACK(GameLobbyJoinRequested_t, 16,
        g.lobby = h.m_steamIDLobby.ConvertToUint64(); g.from = h.m_steamIDFriend.ConvertToUint64();),
    CALLBACK(GameRichPresenceJoinRequested_t, 264,
        g.from = h.m_steamIDFriend.ConvertToUint64(); memcpy(g.connect, h.m_rgchConnect, sizeof g.connect);),
    CALLBACK(LobbyEnter_t, 24,
        g.lobby = h.m_ulSteamIDLobby; g.permissions = h.m_rgfChatPermissions; g.locked = h.m_bLocked;
        g.response = h.m_EChatRoomEnterResponse;),
    CALLBACK(LobbyDataUpdate_t, 24,
        g.lobby = h.m_ulSteamIDLobby; g.member = h.m_ulSteamIDMember; g.success = h.m_bSuccess;),
    CALLBACK(LobbyChatUpdate_t, 32,
        g.lobby = h.m_ulSteamIDLobby; g.changed = h.m_ulSteamIDUserChanged;
        g.by = h.m_ulSteamIDMakingChange; g.state = h.m_rgfChatMemberStateChange;),
    CALLBACK(LobbyMatchList_t, 4, g.matching = h.m_nLobbiesMatching;),
    CALLBACK(LobbyCreated_t, 16, g.result = h.m_eResult; g.lobby = h.m_ulSteamIDLobby;),
    CALLBACK(LeaderboardFindResult_t, 16, g.board = h.m_hSteamLeaderboard; g.found = h.m_bLeaderboardFound;),
    CALLBACK(LeaderboardScoresDownloaded_t, 24,
        g.board = h.m_hSteamLeaderboard; g.entries = h.m_hSteamLeaderboardEntries; g.count = h.m_cEntryCount;),
    CALLBACK(LeaderboardScoreUploaded_t, 32,
        g.success = h.m_bSuccess; g.board = h.m_hSteamLeaderboard; g.score = h.m_nScore;
        g.changed = h.m_bScoreChanged; g.rank = h.m_nGlobalRankNew; g.previous = h.m_nGlobalRankPrevious;),
    CALLBACK(LeaderboardUGCSet_t, 16, g.result = h.m_eResult; g.board = h.m_hSteamLeaderboard;),
    CALLBACK(RemoteStorageFileShareResult_t, 280,
        g.result = h.m_eResult; g.file = h.m_hFile; memcpy(g.name, h.m_rgchFilename, sizeof g.name);),
    CALLBACK(RemoteStorageDownloadUGCResult_t, 296,
        g.result = h.m_eResult; g.file = h.m_hFile; g.app = h.m_nAppID; g.size = h.m_nSizeInBytes;
        memcpy(g.name, h.m_pchFileName, sizeof g.name); g.owner = h.m_ulSteamIDOwner;),
};

/* -------------------------------------- callbacks and call results ------ */

constexpr uint32_t CB_VT_RUN_RESULT = 0, CB_VT_RUN = 4, CB_VT_SIZE = 8;   /* MSVC order */
constexpr uint32_t CB_FLAGS = 4, CB_ID = 8;                               /* fields     */

/* Run a guest CCallbackBase with a structure already in Windows layout. */
void run_guest(uint32_t obj, const void *data, uint32_t size, bool is_result, bool failed, SteamAPICall_t call) {
    const uint32_t va = isaac_guest_alloc(size);
    if (!va) { isaac_log("[isaac][steam] no guest memory for a %u byte callback", size); return; }
    memcpy(isaac_g(va), data, size);
    const uint32_t vt = isaac_r32(obj);
    if (is_result) {
        const uint32_t args[4] = { va, failed, (uint32_t)call, (uint32_t)(call >> 32) };
        isaac_guest_callv(g_cpu, isaac_r32(vt + CB_VT_RUN_RESULT), obj, 4, args);
    } else {
        isaac_guest_callv(g_cpu, isaac_r32(vt + CB_VT_RUN), obj, 1, &va);
    }
    isaac_guest_free(va);
}

/* What Steam holds in place of a guest callback object. */
class proxy final : public CCallbackBase {
public:
    proxy(uint32_t obj, const callback_def *def, SteamAPICall_t call) : obj(obj), def(def), call(call) {
        m_iCallback = def->id;
        m_nCallbackFlags = isaac_r8(obj + CB_FLAGS) & k_ECallbackFlagsGameServer;
    }
    void Run(void *p) override { deliver(p, false, 0, false); }
    void Run(void *p, bool failed, SteamAPICall_t c) override { deliver(p, failed, c, true); }
    int GetCallbackSizeBytes() override { return (int)def->host_size; }
    uint8_t flags() const { return m_nCallbackFlags; }

    const uint32_t             obj;
    const callback_def *const  def;
    const SteamAPICall_t       call;       /* 0 for a plain callback */
    bool                       dead = false;

private:
    void deliver(void *p, bool failed, SteamAPICall_t c, bool is_result) {
        if (dead) return;
        if (call) dead = true;             /* Steam drops a call result once run */
        if (!g_cpu) {
            isaac_log("[isaac][steam] %s arrived outside SteamAPI_RunCallbacks and was dropped", def->name);
            return;
        }
        alignas(8) uint8_t guest[sizeof(win::GetTicketForWebApiResponse_t) + 4] = {};
        static_assert(sizeof guest >= 2572, "the largest structure");
        if (p) def->convert(p, guest);
        run_guest(obj, guest, def->guest_size, is_result, failed, c);
    }
};

/* Both kinds; a guest object has one callback registration, and a call result
 * is named by object and call. Dead ones are freed when Steam is not running
 * them: at the end of the outermost RunCallbacks, or at once outside it. */
std::vector<proxy *> g_proxies;

void sweep_proxies() {
    if (g_cpu) return;
    size_t keep = 0;
    for (proxy *p : g_proxies)
        if (p->dead) delete p; else g_proxies[keep++] = p;
    g_proxies.resize(keep);
}
proxy *find_proxy(uint32_t obj, SteamAPICall_t call) {
    for (proxy *p : g_proxies) if (!p->dead && p->obj == obj && p->call == call) return p;
    return nullptr;
}

/* The conversion for a guest object, checked against the size its own compiler
 * gave the structure. */
const callback_def *def_for(const isaac_cpu *cpu, uint32_t obj, int id) {
    static std::vector<int> refused;
    for (int r : refused) if (r == id) return nullptr;
    for (const callback_def &d : CALLBACKS) {
        if (d.id != id) continue;
        const uint32_t n = isaac_guest_callv(cpu, isaac_r32(isaac_r32(obj) + CB_VT_SIZE), obj, 0, nullptr);
        if (n == d.guest_size) return &d;
        isaac_log("[isaac][steam] %s is %u bytes to the game and %u here: not delivered", d.name, n, d.guest_size);
        refused.push_back(id);
        return nullptr;
    }
    isaac_log("[isaac][steam] callback %d has no conversion: not delivered (object 0x%08x)", id, obj);
    refused.push_back(id);
    return nullptr;
}

/* --------------------------------------------------- read-only results ---- */

/* An asynchronous call that was not made still owes the game its call result. */
struct unmade { SteamAPICall_t call; std::vector<uint8_t> data; uint32_t obj; };
std::vector<unmade> g_unmade;
constexpr SteamAPICall_t UNMADE_BASE = 0x7e57000000000000ull;

template <class W> SteamAPICall_t answer(const W &w) {
    static SteamAPICall_t next = UNMADE_BASE;
    if (g_unmade.size() >= 64) g_unmade.erase(g_unmade.begin());      /* never registered */
    const uint8_t *b = reinterpret_cast<const uint8_t *>(&w);
    g_unmade.push_back({ ++next, std::vector<uint8_t>(b, b + sizeof w), 0 });
    return next;
}
bool is_unmade(SteamAPICall_t c) { return (c & 0xffff000000000000ull) == UNMADE_BASE; }

void deliver_unmade() {
    std::vector<unmade> ready;
    for (size_t i = 0; i < g_unmade.size();) {
        if (!g_unmade[i].obj) { ++i; continue; }
        ready.push_back(std::move(g_unmade[i]));
        g_unmade.erase(g_unmade.begin() + (long)i);
    }
    for (const unmade &u : ready) run_guest(u.obj, u.data.data(), (uint32_t)u.data.size(), true, false, u.call);
}

SteamAPICall_t ro_upload(ISteamUserStats *, SteamLeaderboard_t board, ELeaderboardUploadScoreMethod, int32 score,
                         const int32 *, int) {
    win::LeaderboardScoreUploaded_t w{};
    w.success = 1; w.board = board; w.score = score;
    return answer(w);
}
SteamAPICall_t ro_attach(ISteamUserStats *, SteamLeaderboard_t board, UGCHandle_t) {
    win::LeaderboardUGCSet_t w{};
    w.result = k_EResultOK; w.board = board;
    return answer(w);
}
/* Finding a board is a read; creating one is not. */
SteamAPICall_t ro_find_or_create(ISteamUserStats *s, const char *name, ELeaderboardSortMethod, ELeaderboardDisplayType) {
    return s->FindLeaderboard(name);
}
SteamAPICall_t ro_share(ISteamRemoteStorage *, const char *name) {
    win::RemoteStorageFileShareResult_t w{};
    w.result = k_EResultOK; w.file = UNMADE_BASE;
    if (name) strlcpy(w.name, name, sizeof w.name);
    return answer(w);
}
SteamAPICall_t ro_create_lobby(ISteamMatchmaking *, ELobbyType, int) {
    win::LobbyCreated_t w{};
    w.result = k_EResultFail;
    return answer(w);
}
SteamAPICall_t ro_join_lobby(ISteamMatchmaking *, CSteamID lobby) {
    win::LobbyEnter_t w{};
    w.lobby = lobby.ConvertToUint64(); w.response = k_EChatRoomEnterResponseError;
    return answer(w);
}

/* ------------------------------------------------------ guest arguments ---- */

struct at { const isaac_cpu *cpu; unsigned n; };

/* A by-value argument: one stack slot, or two for the 8-byte types. Pointers go
 * through as host pointers, since everything they point at in these calls has
 * one layout on both sides; LeaderboardEntry_t is the exception below. */
template <class T> struct arg {
    static constexpr unsigned slots = std::is_pointer_v<T> ? 1 : sizeof(T) > 4 ? 2 : 1;
    T v;
    arg(at a) : v(load(a)) {}
    static T load(at a) {
        const uint32_t lo = isaac_arg(a.cpu, a.n);
        if constexpr (std::is_pointer_v<T>) return lo ? static_cast<T>(isaac_g(lo)) : nullptr;
        else if constexpr (std::is_same_v<T, bool>) return (lo & 0xffu) != 0;
        else if constexpr (std::is_same_v<T, CSteamID>) return CSteamID((uint64)isaac_arg(a.cpu, a.n + 1) << 32 | lo);
        else if constexpr (slots == 2) {
            static_assert(std::is_integral_v<T>, "only 64-bit integers take two slots here");
            return (T)((uint64_t)isaac_arg(a.cpu, a.n + 1) << 32 | lo);
        } else {
            static_assert(std::is_integral_v<T> || std::is_enum_v<T>, "unhandled argument type");
            return (T)lo;
        }
    }
};
template <> struct arg<LeaderboardEntry_t *> {
    static constexpr unsigned slots = 1;
    const uint32_t va;
    LeaderboardEntry_t host{}, *v;
    arg(at a) : va(isaac_arg(a.cpu, a.n)), v(va ? &host : nullptr) {
        if (!va) return;
        win::LeaderboardEntry_t g;
        memcpy(&g, isaac_g(va), sizeof g);
        host.m_steamIDUser.SetFromUint64((uint64)g.user[1] << 32 | g.user[0]);
        host.m_nGlobalRank = g.rank; host.m_nScore = g.score; host.m_cDetails = g.details; host.m_hUGC = g.ugc;
    }
    arg(const arg &) = delete;
    ~arg() {
        if (!va) return;
        const uint64 user = host.m_steamIDUser.ConvertToUint64();
        win::LeaderboardEntry_t g{};
        g.user[0] = (uint32_t)user; g.user[1] = (uint32_t)(user >> 32);
        g.rank = host.m_nGlobalRank; g.score = host.m_nScore; g.details = host.m_cDetails; g.ugc = host.m_hUGC;
        memcpy(isaac_g(va), &g, sizeof g);
    }
};

template <class T> void describe(std::string &out, const T &v) {
    if (!out.empty()) out += ", ";
    if constexpr (std::is_same_v<T, const char *>) out += v ? '"' + std::string(v) + '"' : "NULL";
    else if constexpr (std::is_pointer_v<T>) out += v ? "<data>" : "NULL";
    else if constexpr (std::is_same_v<T, CSteamID>) out += std::to_string(v.ConvertToUint64());
    else out += std::to_string((long long)v);
}

/* ------------------------------------------------------------ slots ------ */

/* How a slot behaves under ISAAC_STEAM_READONLY: a READ goes through, a WRITE
 * is logged and reports success, and a function pointer answers in its place. */
constexpr int READ = 0, WRITE = 1;
template <auto RO> constexpr bool answers_itself = !std::is_same_v<decltype(RO), int>;
template <auto RO> constexpr bool is_read = false;
template <> constexpr bool is_read<READ> = true;

template <class M> struct sig;
template <class R, class C, class... A> struct sig<R (C::*)(A...)> {
    using ret = R;
    using iface = C;
    static constexpr unsigned hidden = std::is_same_v<R, CSteamID>;      /* return buffer */
    static constexpr uint16_t bytes = (uint16_t)(4u * (hidden + (0u + ... + arg<A>::slots)));
    static constexpr std::array<unsigned, sizeof...(A) + 1> offsets() {
        std::array<unsigned, sizeof...(A) + 1> o{};
        const unsigned w[] = { arg<A>::slots..., 0u };
        unsigned n = hidden;
        for (size_t i = 0; i < o.size(); ++i) { o[i] = n; n += w[i]; }
        return o;
    }
};

template <class R> void give(isaac_cpu *cpu, R r) {
    if constexpr (std::is_same_v<R, const char *>) cpu->EAX = guest_string(r);
    else if constexpr (std::is_same_v<R, CSteamID>) {
        const uint32_t va = isaac_arg(cpu, 0);
        const uint64 v = r.ConvertToUint64();
        memcpy(isaac_g(va), &v, 8);
        cpu->EAX = va;
    } else {
        static_assert(std::is_integral_v<R> || std::is_enum_v<R>, "unhandled return type");
        if constexpr (sizeof(R) == 8) isaac_ret64(cpu, (uint64_t)r);
        else cpu->EAX = (uint32_t)r;
    }
}

template <auto M, auto RO> const char *g_slot_name;

template <auto M, auto RO, class R, class C, class... A, size_t... I>
void forward(isaac_cpu *cpu, R (C::*)(A...), std::index_sequence<I...>) {
    static constexpr auto off = sig<R (C::*)(A...)>::offsets();
    std::tuple<arg<A>...> a(at{ cpu, off[I] }...);
    C *real = g_real<C>;

    if constexpr (!is_read<RO>) {
        static unsigned calls;
        const bool say = ++calls <= 64;
        std::string text;
        if (say) (describe(text, std::get<I>(a).v), ...);
        if (readonly()) {
            if (say) isaac_log("[isaac][steam][readonly] would call %s(%s)", g_slot_name<M, RO>, text.c_str());
            if constexpr (answers_itself<RO>) give<R>(cpu, RO(real, std::get<I>(a).v...));
            else if constexpr (std::is_same_v<R, bool>) cpu->EAX = 1;
            else static_assert(std::is_void_v<R>, "a write with this result needs its own answer");
            return;
        }
        if (say) isaac_log("[isaac][steam] %s(%s)%s", g_slot_name<M, RO>, text.c_str(),
                           calls == 64 ? " (further calls not logged)" : "");
    }
    if constexpr (std::is_void_v<R>) (real->*M)(std::get<I>(a).v...);
    else give<R>(cpu, (real->*M)(std::get<I>(a).v...));
}
template <class R, class C, class... A> constexpr auto indices(R (C::*)(A...)) { return std::index_sequence_for<A...>{}; }
template <auto M, auto RO> void thunk(isaac_cpu *restrict cpu) { forward<M, RO>(cpu, M, indices(M)); }

struct slot {
    uint16_t      n;
    uint16_t      bytes;
    const char   *name;
    isaac_shim_fn fn;
    const char  **name_out;
};
#define METHOD(n, I, m, mode)          { n, sig<decltype(&I::m)>::bytes, #I "::" #m, thunk<&I::m, mode>, &g_slot_name<&I::m, mode> }
#define OVERLOAD(n, I, m, type, mode)                                                        \
    { n, sig<type>::bytes, #I "::" #m, thunk<static_cast<type>(&I::m), mode>,                \
      &g_slot_name<static_cast<type>(&I::m), mode> }

/* bool GetItemInstallInfo(PublishedFileId_t, uint64 *size, char *folder, uint32 cap, uint32 *time).
 * Steam names a folder on this Mac; the game needs the name its file layer
 * knows it by. */
const char *g_install_info_name;
void item_install_info(isaac_cpu *restrict cpu) {
    const PublishedFileId_t item = (PublishedFileId_t)isaac_arg(cpu, 1) << 32 | isaac_arg(cpu, 0);
    const uint32_t size = isaac_arg(cpu, 2), folder = isaac_arg(cpu, 3), cap = isaac_arg(cpu, 4), time = isaac_arg(cpu, 5);
    char host[1024] = "", guest[1024];
    cpu->EAX = 0;
    if (!g_real<ISteamUGC>->GetItemInstallInfo(item, size ? static_cast<uint64 *>(isaac_g(size)) : nullptr, host, sizeof host,
                                               time ? static_cast<uint32 *>(isaac_g(time)) : nullptr)) return;
    if (!isaac_fs_guest_path(host, guest, sizeof guest) || strlen(guest) >= cap) {
        isaac_log("[isaac][steam] Workshop item %llu is in %s, which the game cannot reach: reported as not installed", item, host);
        return;
    }
    if (folder) strcpy(static_cast<char *>(isaac_g(folder)), guest);
    cpu->EAX = 1;
}

/* bool ResetAllStats(bool). The game's one call (0x9c9b55) wipes every
 * achievement when the stat "version" is not 1000, which is how it sets up a
 * new account. The wipe cannot be undone, so the condition is read again here:
 * an account that is set up is never wiped, whatever led the game to ask. */
void reset_all_stats(isaac_cpu *restrict cpu) {
    int32 version = 0;
    if (g_real<ISteamUserStats>->GetStat("version", &version) && version != 1000) {
        thunk<&ISteamUserStats::ResetAllStats, WRITE>(cpu);
        return;
    }
    isaac_log("[isaac][steam] REFUSED ISteamUserStats::ResetAllStats: this account's stats are set up or unreadable "
              "(version %d); called from 0x%08x", (int)version, isaac_retaddr(cpu));
    cpu->EAX = 0;
}

using get_int = bool (ISteamUserStats::*)(const char *, int32 *);
using set_int = bool (ISteamUserStats::*)(const char *, int32);
using limits_int = bool (ISteamUserStats::*)(const char *, int32 *, int32 *);

const slot USER_STATS[] = {
    OVERLOAD(1, ISteamUserStats, GetStat, get_int, READ),
    OVERLOAD(3, ISteamUserStats, SetStat, set_int, WRITE),
    METHOD(5, ISteamUserStats, GetAchievement, READ),
    METHOD(6, ISteamUserStats, SetAchievement, WRITE),
    METHOD(7, ISteamUserStats, ClearAchievement, WRITE),
    METHOD(9, ISteamUserStats, StoreStats, WRITE),
    METHOD(12, ISteamUserStats, IndicateAchievementProgress, WRITE),
    { 20, sig<decltype(&ISteamUserStats::ResetAllStats)>::bytes, "ISteamUserStats::ResetAllStats", reset_all_stats,
      &g_slot_name<&ISteamUserStats::ResetAllStats, WRITE> },
    METHOD(21, ISteamUserStats, FindOrCreateLeaderboard, ro_find_or_create),
    METHOD(22, ISteamUserStats, FindLeaderboard, READ),
    METHOD(23, ISteamUserStats, GetLeaderboardName, READ),
    METHOD(24, ISteamUserStats, GetLeaderboardEntryCount, READ),
    METHOD(25, ISteamUserStats, GetLeaderboardSortMethod, READ),
    METHOD(27, ISteamUserStats, DownloadLeaderboardEntries, READ),
    METHOD(29, ISteamUserStats, GetDownloadedLeaderboardEntry, READ),
    METHOD(30, ISteamUserStats, UploadLeaderboardScore, ro_upload),
    METHOD(31, ISteamUserStats, AttachLeaderboardUGC, ro_attach),
    OVERLOAD(43, ISteamUserStats, GetAchievementProgressLimits, limits_int, READ),
};
const slot REMOTE_STORAGE[] = {
    METHOD(0, ISteamRemoteStorage, FileWrite, WRITE),
    METHOD(1, ISteamRemoteStorage, FileRead, READ),
    METHOD(6, ISteamRemoteStorage, FileDelete, WRITE),
    METHOD(7, ISteamRemoteStorage, FileShare, ro_share),
    METHOD(13, ISteamRemoteStorage, FileExists, READ),
    METHOD(15, ISteamRemoteStorage, GetFileSize, READ),
    METHOD(24, ISteamRemoteStorage, UGCDownload, READ),
    METHOD(27, ISteamRemoteStorage, UGCRead, READ),
};
const slot UGC[] = {
    METHOD(74, ISteamUGC, GetNumSubscribedItems, READ),
    METHOD(75, ISteamUGC, GetSubscribedItems, READ),
    METHOD(76, ISteamUGC, GetItemState, READ),
    { 77, sig<decltype(&ISteamUGC::GetItemInstallInfo)>::bytes, "ISteamUGC::GetItemInstallInfo", item_install_info,
      &g_install_info_name },
};
const slot APPS[] = {
    METHOD(7, ISteamApps, BIsDlcInstalled, READ),
};
const slot UTILS[] = {
    METHOD(3, ISteamUtils, GetServerRealTime, READ),
    METHOD(5, ISteamUtils, GetImageSize, READ),
    METHOD(6, ISteamUtils, GetImageRGBA, READ),
    METHOD(9, ISteamUtils, GetAppID, READ),
};
const slot FRIENDS[] = {
    METHOD(0, ISteamFriends, GetPersonaName, READ),
    METHOD(2, ISteamFriends, GetPersonaState, READ),
    METHOD(3, ISteamFriends, GetFriendCount, READ),
    METHOD(4, ISteamFriends, GetFriendByIndex, READ),
    METHOD(5, ISteamFriends, GetFriendRelationship, READ),
    METHOD(6, ISteamFriends, GetFriendPersonaState, READ),
    METHOD(7, ISteamFriends, GetFriendPersonaName, READ),
    METHOD(8, ISteamFriends, GetFriendGamePlayed, READ),
    METHOD(29, ISteamFriends, ActivateGameOverlayToUser, READ),
    METHOD(34, ISteamFriends, GetSmallFriendAvatar, READ),
    METHOD(35, ISteamFriends, GetMediumFriendAvatar, READ),
    METHOD(36, ISteamFriends, GetLargeFriendAvatar, READ),
    METHOD(37, ISteamFriends, RequestUserInformation, READ),
    METHOD(43, ISteamFriends, SetRichPresence, WRITE),
    METHOD(45, ISteamFriends, GetFriendRichPresence, READ),
    METHOD(49, ISteamFriends, InviteUserToGame, WRITE),
};
const slot MATCHMAKING[] = {
    METHOD(4, ISteamMatchmaking, RequestLobbyList, READ),
    METHOD(5, ISteamMatchmaking, AddRequestLobbyListStringFilter, READ),
    METHOD(6, ISteamMatchmaking, AddRequestLobbyListNumericalFilter, READ),
    METHOD(7, ISteamMatchmaking, AddRequestLobbyListNearValueFilter, READ),
    METHOD(8, ISteamMatchmaking, AddRequestLobbyListFilterSlotsAvailable, READ),
    METHOD(9, ISteamMatchmaking, AddRequestLobbyListDistanceFilter, READ),
    METHOD(10, ISteamMatchmaking, AddRequestLobbyListResultCountFilter, READ),
    METHOD(12, ISteamMatchmaking, GetLobbyByIndex, READ),
    METHOD(13, ISteamMatchmaking, CreateLobby, ro_create_lobby),
    METHOD(14, ISteamMatchmaking, JoinLobby, ro_join_lobby),
    METHOD(15, ISteamMatchmaking, LeaveLobby, WRITE),
    METHOD(16, ISteamMatchmaking, InviteUserToLobby, WRITE),
    METHOD(17, ISteamMatchmaking, GetNumLobbyMembers, READ),
    METHOD(18, ISteamMatchmaking, GetLobbyMemberByIndex, READ),
    METHOD(19, ISteamMatchmaking, GetLobbyData, READ),
    METHOD(20, ISteamMatchmaking, SetLobbyData, WRITE),
    METHOD(23, ISteamMatchmaking, DeleteLobbyData, WRITE),
    METHOD(24, ISteamMatchmaking, GetLobbyMemberData, READ),
    METHOD(25, ISteamMatchmaking, SetLobbyMemberData, WRITE),
    METHOD(28, ISteamMatchmaking, RequestLobbyData, READ),
    METHOD(32, ISteamMatchmaking, GetLobbyMemberLimit, READ),
    METHOD(33, ISteamMatchmaking, SetLobbyType, WRITE),
    METHOD(34, ISteamMatchmaking, SetLobbyJoinable, WRITE),
};
const slot USER[] = {
    METHOD(1, ISteamUser, BLoggedOn, READ),
    METHOD(2, ISteamUser, GetSteamID, READ),
    METHOD(14, ISteamUser, GetAuthTicketForWebApi, READ),
};
const slot NETWORKING[] = {
    METHOD(0, ISteamNetworking, SendP2PPacket, WRITE),
    METHOD(1, ISteamNetworking, IsP2PPacketAvailable, READ),
    METHOD(2, ISteamNetworking, ReadP2PPacket, READ),
    METHOD(4, ISteamNetworking, CloseP2PSessionWithUser, READ),
};

/* ------------------------------------------------------- interfaces ------ */

constexpr unsigned MAX_SLOTS = 94;

struct interface {
    const char *version, *name;
    unsigned    nslots;
    const slot *used;
    unsigned    nused;
    void      (*set_real)(void *);
    uint32_t    object;              /* guest: { vtable }, built on first use */
};
template <class I> void set_real(void *p) { g_real<I> = static_cast<I *>(p); }
#define INTERFACE(I, version, nslots, used) \
    { version, #I, nslots, used, sizeof used / sizeof used[0], set_real<I>, 0 }

interface g_interfaces[] = {
    INTERFACE(ISteamUserStats, STEAMUSERSTATS_INTERFACE_VERSION, 44, USER_STATS),
    INTERFACE(ISteamRemoteStorage, STEAMREMOTESTORAGE_INTERFACE_VERSION, 59, REMOTE_STORAGE),
    INTERFACE(ISteamUGC, STEAMUGC_INTERFACE_VERSION, 94, UGC),
    INTERFACE(ISteamApps, STEAMAPPS_INTERFACE_VERSION, 33, APPS),
    INTERFACE(ISteamUtils, STEAMUTILS_INTERFACE_VERSION, 39, UTILS),
    INTERFACE(ISteamFriends, STEAMFRIENDS_INTERFACE_VERSION, 80, FRIENDS),
    INTERFACE(ISteamMatchmaking, STEAMMATCHMAKING_INTERFACE_VERSION, 38, MATCHMAKING),
    INTERFACE(ISteamUser, STEAMUSER_INTERFACE_VERSION, 33, USER),
    INTERFACE(ISteamNetworking, STEAMNETWORKING_INTERFACE_VERSION, 22, NETWORKING),
};
constexpr unsigned NINTERFACES = sizeof g_interfaces / sizeof g_interfaces[0];

/* A slot no call site in the exe uses. Its arguments are unknown to us, so
 * there is no safe way to return from it. */
template <unsigned F, unsigned N> void unused_slot(isaac_cpu *restrict cpu) {
    isaac_log("[isaac][TRAP] %s slot %u (vtable+0x%x) is not bridged; called from 0x%08x",
              g_interfaces[F].name, N, 4u * N, isaac_retaddr(cpu));
    isaac_shutdown("unbridged Steam interface method reached");
    abort();
}
template <unsigned F, size_t... N> constexpr std::array<isaac_shim_fn, sizeof...(N)> unused_row(std::index_sequence<N...>) {
    return { unused_slot<F, (unsigned)N>... };
}
template <size_t... F> constexpr auto unused_table(std::index_sequence<F...>) {
    return std::array{ unused_row<(unsigned)F>(std::make_index_sequence<MAX_SLOTS>{})... };
}
constexpr auto UNUSED = unused_table(std::make_index_sequence<NINTERFACES>{});

uint32_t guest_object(interface &f) {
    if (f.object) return f.object;
    const unsigned index = (unsigned)(&f - g_interfaces);
    const uint32_t obj = isaac_guest_alloc(8u + 4u * f.nslots), vt = obj + 8u;
    if (!obj) { isaac_log("[isaac][steam] no guest memory for %s", f.name); return 0; }
    for (unsigned n = 0; n < f.nslots; ++n) {
        char name[64];
        snprintf(name, sizeof name, "%s slot %u", f.name, n);
        isaac_shim_fn fn = UNUSED[index][n];
        uint16_t bytes = 0;
        const char *token_name = name;
        for (unsigned k = 0; k < f.nused; ++k) {
            const slot &s = f.used[k];
            if (s.n != n) continue;
            *s.name_out = token_name = s.name;
            fn = s.fn;
            bytes = s.bytes;
        }
        isaac_w32(vt + 4u * n, isaac_native_token(token_name, fn, bytes));
    }
    isaac_w32(obj, vt);
    isaac_w32(obj + 4u, 0);
    return f.object = obj;
}

void forget_interfaces() { for (interface &f : g_interfaces) f.set_real(nullptr); }

}  // namespace

/* ------------------------------------------------------------ imports ---- */

#define SHIM(symbol) extern "C" void imp_steam_api__##symbol(isaac_cpu *restrict cpu)

/* ESteamAPIInitResult SteamInternal_SteamAPI_Init(const char *versions, SteamErrMsg *err) */
SHIM(SteamInternal_SteamAPI_Init) {
    const uint32_t versions = isaac_arg(cpu, 0), err_va = isaac_arg(cpu, 1);
    SteamErrMsg err = "ISAAC_STEAM=0";
    ESteamAPIInitResult r = k_ESteamAPIInitResult_NoSteamClient;
    if (steam_wanted()) {
        err[0] = 0;
        /* Steam sets these when it launches the game; started any other way,
         * the game is still this app. */
        setenv("SteamAppId", "250900", 0);
        setenv("SteamGameId", "250900", 0);
        r = SteamInternal_SteamAPI_Init(versions ? static_cast<const char *>(isaac_g(versions)) : nullptr, &err);
    }
    if (r == k_ESteamAPIInitResult_OK) {
        if (!g_up) { g_up = true; ++g_session; }
        isaac_log("[isaac][steam] connected%s", readonly() ? " (read-only)" : "");
    } else {
        isaac_log("[isaac][steam] not available (%d): %s", (int)r, err);
    }
    if (err_va) memcpy(isaac_g(err_va), err, sizeof err);
    cpu->EAX = (uint32_t)r;
}

SHIM(SteamAPI_Shutdown) {
    (void)cpu;
    if (!g_up) return;
    g_up = false;
    ++g_session;
    forget_interfaces();
    SteamAPI_Shutdown();
}

SHIM(SteamAPI_GetHSteamUser) { cpu->EAX = g_up ? (uint32_t)SteamAPI_GetHSteamUser() : 0u; }

/* void *SteamInternal_FindOrCreateUserInterface(HSteamUser user, const char *version) */
SHIM(SteamInternal_FindOrCreateUserInterface) {
    char version[96];
    const HSteamUser user = (HSteamUser)isaac_arg(cpu, 0);
    const char *v = isaac_guest_cstr(isaac_arg(cpu, 1), version, sizeof version, "Steam interface version");
    cpu->EAX = 0;
    if (!g_up || !v) return;
    for (interface &f : g_interfaces) {
        if (strcmp(f.version, v)) continue;
        void *real = SteamInternal_FindOrCreateUserInterface(user, v);
        f.set_real(real);
        if (real) cpu->EAX = guest_object(f);
        else isaac_log("[isaac][steam] this Steam client does not offer %s", v);
        return;
    }
    isaac_log("[isaac][steam] the game asked for %s, which is not bridged: it gets NULL", v);
}

/* void *SteamInternal_ContextInit(void *ctx): ctx is { void (*init)(void **), session, interface }.
 * The init function is guest code that fetches the interface; it runs once per
 * Steam session. */
SHIM(SteamInternal_ContextInit) {
    const uint32_t ctx = isaac_arg(cpu, 0), out = ctx + 8u;
    if (isaac_r32(ctx + 4u) != g_session) {
        isaac_guest_callv(cpu, isaac_r32(ctx), 0, 1, &out);
        isaac_w32(ctx + 4u, g_session);
    }
    cpu->EAX = out;
}

/* void SteamAPI_RegisterCallback(CCallbackBase *cb, int id). The game does this
 * from static constructors, before Steam is up; Steam accepts that. */
SHIM(SteamAPI_RegisterCallback) {
    const uint32_t obj = isaac_arg(cpu, 0);
    const int id = (int)isaac_arg(cpu, 1);
    uint8_t flags = isaac_r8(obj + CB_FLAGS) | 1u;
    isaac_w32(obj + CB_ID, (uint32_t)id);
    if (steam_wanted()) {
        if (proxy *old = find_proxy(obj, 0)) { SteamAPI_UnregisterCallback(old); old->dead = true; }
        if (const callback_def *def = def_for(cpu, obj, id)) {
            proxy *p = new proxy(obj, def, 0);
            g_proxies.push_back(p);
            SteamAPI_RegisterCallback(p, id);
            flags |= p->flags();
        }
        sweep_proxies();
    }
    *static_cast<uint8_t *>(isaac_g(obj + CB_FLAGS)) = flags;
}

SHIM(SteamAPI_UnregisterCallback) {
    const uint32_t obj = isaac_arg(cpu, 0);
    if (proxy *p = find_proxy(obj, 0)) {
        SteamAPI_UnregisterCallback(p);
        p->dead = true;
        sweep_proxies();
    }
    *static_cast<uint8_t *>(isaac_g(obj + CB_FLAGS)) &= (uint8_t)~1u;
}

/* void SteamAPI_RegisterCallResult(CCallbackBase *cb, SteamAPICall_t call) */
SHIM(SteamAPI_RegisterCallResult) {
    const uint32_t obj = isaac_arg(cpu, 0);
    const SteamAPICall_t call = (SteamAPICall_t)isaac_arg(cpu, 2) << 32 | isaac_arg(cpu, 1);
    if (is_unmade(call)) {
        for (unmade &u : g_unmade) if (u.call == call) u.obj = obj;
        return;
    }
    if (!g_up || !call) return;
    const callback_def *def = def_for(cpu, obj, (int)isaac_r32(obj + CB_ID));
    if (!def) return;
    proxy *p = new proxy(obj, def, call);
    g_proxies.push_back(p);
    SteamAPI_RegisterCallResult(p, call);
}

SHIM(SteamAPI_UnregisterCallResult) {
    const uint32_t obj = isaac_arg(cpu, 0);
    const SteamAPICall_t call = (SteamAPICall_t)isaac_arg(cpu, 2) << 32 | isaac_arg(cpu, 1);
    for (size_t i = 0; i < g_unmade.size(); ++i)
        if (g_unmade[i].call == call && g_unmade[i].obj == obj) { g_unmade.erase(g_unmade.begin() + (long)i); return; }
    if (proxy *p = find_proxy(obj, call)) {
        SteamAPI_UnregisterCallResult(p, call);
        p->dead = true;
        sweep_proxies();
    }
}

SHIM(SteamAPI_RunCallbacks) {
    if (!g_up) return;
    const isaac_cpu *outer = g_cpu;
    g_cpu = cpu;
    SteamAPI_RunCallbacks();
    deliver_unmade();
    g_cpu = outer;
    sweep_proxies();
}
