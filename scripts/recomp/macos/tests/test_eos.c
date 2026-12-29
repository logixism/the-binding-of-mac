/* test_eos.c -- the EOS shims, called as the guest calls them, on the real SDK.
 *
 * Needs the generated eos_shims.inc, the SDK headers and dylib, and an rpath to
 * libsteam_api.dylib. Made-up product ids, no login, no Steam session. What
 * needs a signed-in user (packets, lobby details, presence, login results) runs
 * against the fakes below, through the same shims. */
#include <stdarg.h>
#include "eos_sdk.h"
#include "eos_auth.h"
#include "eos_lobby.h"
#include "eos_p2p.h"
#include "eos_presence.h"

static int g_fake;
static EOS_EResult fake_send(EOS_HP2P h, const EOS_P2P_SendPacketOptions *o);
static EOS_EResult fake_receive(EOS_HP2P h, const EOS_P2P_ReceivePacketOptions *o, EOS_ProductUserId *peer,
                                EOS_P2P_SocketId *socket, uint8_t *channel, void *data, uint32_t *n);
static EOS_EResult fake_copy_info(EOS_HLobbyDetails h, const EOS_LobbyDetails_CopyInfoOptions *o, EOS_LobbyDetails_Info **out);
static void fake_info_release(EOS_LobbyDetails_Info *i);
static EOS_EResult fake_copy_presence(EOS_HPresence h, const EOS_Presence_CopyPresenceOptions *o, EOS_Presence_Info **out);
static void fake_presence_release(EOS_Presence_Info *i);
static EOS_EResult fake_copy_attribute(EOS_HLobbyDetails h, const EOS_LobbyDetails_CopyAttributeByKeyOptions *o, EOS_Lobby_Attribute **out);
static void fake_attribute_release(EOS_Lobby_Attribute *a);
static void fake_login(EOS_HAuth h, const EOS_Auth_LoginOptions *o, void *cd, const EOS_Auth_OnLoginCallback cb);
static EOS_EResult fake_copy_details(EOS_HLobby h, const EOS_Lobby_CopyLobbyDetailsHandleOptions *o, EOS_HLobbyDetails *out);
static void fake_details_release(EOS_HLobbyDetails h);
#define EOS_P2P_SendPacket(...) (g_fake ? fake_send : (EOS_P2P_SendPacket))(__VA_ARGS__)
#define EOS_P2P_ReceivePacket(...) (g_fake ? fake_receive : (EOS_P2P_ReceivePacket))(__VA_ARGS__)
#define EOS_LobbyDetails_CopyInfo(...) (g_fake ? fake_copy_info : (EOS_LobbyDetails_CopyInfo))(__VA_ARGS__)
#define EOS_LobbyDetails_Info_Release(...) (g_fake ? fake_info_release : (EOS_LobbyDetails_Info_Release))(__VA_ARGS__)
#define EOS_Presence_CopyPresence(...) (g_fake ? fake_copy_presence : (EOS_Presence_CopyPresence))(__VA_ARGS__)
#define EOS_Presence_Info_Release(...) (g_fake ? fake_presence_release : (EOS_Presence_Info_Release))(__VA_ARGS__)
#define EOS_LobbyDetails_CopyAttributeByKey(...) (g_fake ? fake_copy_attribute : (EOS_LobbyDetails_CopyAttributeByKey))(__VA_ARGS__)
#define EOS_Lobby_Attribute_Release(...) (g_fake ? fake_attribute_release : (EOS_Lobby_Attribute_Release))(__VA_ARGS__)
#define EOS_Auth_Login(...) (g_fake ? fake_login : (EOS_Auth_Login))(__VA_ARGS__)
#define EOS_Lobby_CopyLobbyDetailsHandle(...) (g_fake ? fake_copy_details : (EOS_Lobby_CopyLobbyDetailsHandle))(__VA_ARGS__)
#define EOS_LobbyDetails_Release(...) (g_fake ? fake_details_release : (EOS_LobbyDetails_Release))(__VA_ARGS__)

#include "../src/mac_eos.c"

#include <sys/mman.h>

static int g_checks, g_failed;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAIL %s:%d  %s\n", __func__, __LINE__, #x); } } while (0)

/* ------------------------------------------------------- the fake guest --- */

#define HEAP 0x10000000u
#define HEAP_END 0x11000000u
#define STACK_TOP 0x02000000u
static uint32_t g_heap = HEAP, g_live;
static char g_log[1 << 16];

void isaac_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    size_t n = strlen(g_log);
    vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    va_end(ap);
    if (getenv("ISAAC_EOS_TRACE")) puts(g_log + n);
}
/* Each block sits between a size word and a guard word; freeing checks both. */
uint32_t isaac_guest_alloc(uint32_t n) {
    uint32_t va = (g_heap + 15u) & ~7u;
    g_heap = va + n + 8u;
    if (g_heap > HEAP_END) return 0;
    memset(isaac_g(va), 0xCC, n);
    isaac_w32(va - 4u, n);
    uint32_t guard = 0xFEEDFACEu;
    memcpy(isaac_g(va + n), &guard, 4);
    ++g_live;
    return va;
}
void isaac_guest_free(uint32_t va) {
    uint32_t guard, n = isaac_r32(va - 4u);
    memcpy(&guard, isaac_g(va + n), 4);
    CHECK(n != 0xDEADu && guard == 0xFEEDFACEu);
    memset(isaac_g(va), 0xDD, n);
    isaac_w32(va - 4u, 0xDEADu);
    --g_live;
}

typedef void (*guest_fn)(uint32_t arg);
static guest_fn g_guest_fn[16];
#define FN(i) (0x00500000u + 16u * (i))
uint32_t isaac_guest_callv(const isaac_cpu *cpu, uint32_t fn, uint32_t ecx, unsigned nargs, const uint32_t *args) {
    CHECK(nargs == 1 && cpu->ESP < STACK_TOP);
    g_guest_fn[(fn - FN(0)) / 16u](args[0]);
    return 0;
}

static CpuState g_state;
static uint32_t call(isaac_shim_fn fn, unsigned n, ...) {
    va_list ap;
    const uint32_t esp = STACK_TOP - 0x1000u;
    va_start(ap, n);
    isaac_w32(esp, 0x00401234u);
    for (unsigned i = 0; i < n; ++i) isaac_w32(esp + 4u + 4u * i, va_arg(ap, uint32_t));
    va_end(ap);
    CpuState cpu = g_state;
    cpu.ESP = esp;
    cpu.EAX = 0xBADBADu;
    fn(&cpu);
    CHECK(cpu.ESP == esp && g_cpu == NULL);
    g_state.EDX = cpu.EDX;
    return cpu.EAX;
}
#define I(name) imp_eossdk_win32_shipping___EOS_##name

/* Guest scratch data, deliberately on 4-byte boundaries only, as on its stack. */
static uint32_t g_data = 0x01000004u;
static uint32_t put(const void *p, size_t n) {
    uint32_t va = g_data;
    memcpy(isaac_g(va), p, n);
    g_data += (uint32_t)((n + 7u) & ~3u);
    return va;
}
static uint32_t str(const char *s) { return s ? put(s, strlen(s) + 1) : 0; }
#define PUT(...) put(&(__VA_ARGS__), sizeof(__VA_ARGS__))
static const char *gs(uint32_t va) { return va ? isaac_g(va) : ""; }

/* --------------------------------------------------------------- fakes --- */

static EOS_ProductUserId g_u1, g_u2;
static uint8_t g_wire[2048];
static uint32_t g_wire_n;
static const void *g_send_data;
static EOS_EResult fake_send(EOS_HP2P h, const EOS_P2P_SendPacketOptions *o) {
    CHECK(o->ApiVersion == 3 && o->LocalUserId == g_u1 && o->RemoteUserId == g_u2);
    CHECK(o->SocketId->ApiVersion == 1 && !strcmp(o->SocketId->SocketName, "KAGE"));
    CHECK(o->Channel == 7 && o->bAllowDelayedDelivery == 1 && o->Reliability == EOS_PR_ReliableOrdered);
    CHECK(o->bDisableAutoAcceptConnection == 0);
    g_send_data = o->Data;
    memcpy(g_wire, o->Data, g_wire_n = o->DataLengthBytes);
    return EOS_Success;
}
static EOS_EResult fake_receive(EOS_HP2P h, const EOS_P2P_ReceivePacketOptions *o, EOS_ProductUserId *peer,
                                EOS_P2P_SocketId *socket, uint8_t *channel, void *data, uint32_t *n) {
    CHECK(o->ApiVersion == 2 && o->LocalUserId == g_u2 && *o->RequestedChannel == 7);
    if (!g_wire_n) return EOS_NotFound;
    CHECK(o->MaxDataSizeBytes == g_wire_n);
    *peer = g_u1;
    socket->ApiVersion = 1;
    strcpy(socket->SocketName, "KAGE");
    *channel = 7;
    memcpy(data, g_wire, *n = g_wire_n);
    return EOS_Success;
}

static int g_released;
static const uint32_t k_platforms[3] = { 1, 1000, 0xFFFFFFFFu };
static EOS_LobbyDetails_Info g_info = {
    .ApiVersion = 3, .LobbyId = "lobby-1", .PermissionLevel = EOS_LPL_INVITEONLY, .AvailableSlots = 2,
    .MaxMembers = 4, .bAllowInvites = 1, .BucketId = "bucket", .bAllowHostMigration = 1, .bRTCRoomEnabled = 0,
    .bAllowJoinById = 1, .bRejoinAfterKickRequiresInvite = 0, .bPresenceEnabled = 1,
    .AllowedPlatformIds = k_platforms, .AllowedPlatformIdsCount = 3 };
static EOS_EResult fake_copy_info(EOS_HLobbyDetails h, const EOS_LobbyDetails_CopyInfoOptions *o, EOS_LobbyDetails_Info **out) {
    g_info.LobbyOwnerUserId = g_u2;
    *out = &g_info;
    return EOS_Success;
}
static void fake_info_release(EOS_LobbyDetails_Info *i) { CHECK(i == &g_info); ++g_released; }

static const EOS_Presence_DataRecord k_records[2] = { { 1, "KAGE_PRESENCE_LOBBY_ID", "abc" }, { 1, "empty", "" } };
static EOS_Presence_Info g_presence = {
    .ApiVersion = 3, .Status = EOS_PS_Away, .ProductId = "p", .ProductVersion = NULL, .Platform = "MAC",
    .RichText = "Basement \xE2\x98\xA0", .RecordsCount = 2, .Records = k_records, .ProductName = "Isaac",
    .IntegratedPlatform = "STEAM" };
static EOS_EResult fake_copy_presence(EOS_HPresence h, const EOS_Presence_CopyPresenceOptions *o, EOS_Presence_Info **out) {
    g_presence.UserId = o->TargetUserId;
    *out = &g_presence;
    return EOS_Success;
}
static void fake_presence_release(EOS_Presence_Info *i) { CHECK(i == &g_presence); ++g_released; }

static EOS_Lobby_AttributeData g_attr_data = { .ApiVersion = 1, .Key = "key" };
static EOS_Lobby_Attribute g_attr = { .ApiVersion = 1, .Data = &g_attr_data, .Visibility = EOS_LAT_PRIVATE };
static EOS_EResult fake_copy_attribute(EOS_HLobbyDetails h, const EOS_LobbyDetails_CopyAttributeByKeyOptions *o, EOS_Lobby_Attribute **out) {
    if (strcmp(o->AttrKey, "key")) return EOS_NotFound;
    *out = &g_attr;
    return EOS_Success;
}
static void fake_attribute_release(EOS_Lobby_Attribute *a) { CHECK(a == &g_attr); ++g_released; }

/* A login that first asks for a PIN: one delegate, two calls. */
static void *g_login_cd;
static EOS_Auth_OnLoginCallback g_login_cb;
static void fake_login(EOS_HAuth h, const EOS_Auth_LoginOptions *o, void *cd, const EOS_Auth_OnLoginCallback cb) {
    CHECK(o->ApiVersion == 3 && o->Credentials->ApiVersion == 4 && o->Credentials->Id == NULL);
    CHECK(!strcmp(o->Credentials->Token, "not-a-token") && o->Credentials->Type == EOS_LCT_ExternalAuth);
    CHECK(o->Credentials->SystemAuthCredentialsOptions == NULL);
    CHECK(o->Credentials->ExternalType == EOS_ECT_STEAM_SESSION_TICKET && o->ScopeFlags == EOS_AS_Presence);
    CHECK(o->LoginFlags == 0x100000002ull);
    g_login_cd = cd;
    g_login_cb = cb;
}

static char g_details_object[8];
static int g_details_released;
static EOS_EResult fake_copy_details(EOS_HLobby h, const EOS_Lobby_CopyLobbyDetailsHandleOptions *o, EOS_HLobbyDetails *out) {
    if (!o->LobbyId || strcmp(o->LobbyId, "lobby-1")) return EOS_NotFound;       /* *out untouched */
    *out = (EOS_HLobbyDetails)(void *)g_details_object;
    return EOS_Success;
}
static void fake_details_release(EOS_HLobbyDetails h) { if (h) ++g_details_released; }

/* -------------------------------------------------- guest-side callbacks - */

static uint32_t g_got_n, g_got_data, g_got_result;
static void on_result(uint32_t va) {       /* any info that starts ResultCode, ClientData */
    ++g_got_n;
    g_got_result = isaac_r32(va);
    g_got_data = isaac_r32(va + 4u);
}
static G_EOS_Auth_LoginCallbackInfo g_login;
static char g_pin[64], g_uri[64];
static void on_login(uint32_t va) {
    ++g_got_n;
    memcpy(&g_login, isaac_g(va), sizeof g_login);
    g_pin[0] = g_uri[0] = 0;
    if (g_login.PinGrantInfo) {
        G_EOS_Auth_PinGrantInfo p;
        memcpy(&p, isaac_g(g_login.PinGrantInfo), sizeof p);
        CHECK(p.ApiVersion == 2 && p.ExpiresIn == 600 && p.VerificationURIComplete == 0);
        strcpy(g_pin, gs(p.UserCode));
        strcpy(g_uri, gs(p.VerificationURI));
    }
}
static uint32_t g_log_seen, g_log_thread_seen, g_log_level;
static void on_guest_log(uint32_t va) {
    CHECK(pthread_main_np());
    G_EOS_LogMessage m;
    memcpy(&m, isaac_g(va), sizeof m);
    ++g_log_seen;
    if (!strcmp(gs(m.Category), "TestThread") && !strcmp(gs(m.Message), "from another thread")) {
        ++g_log_thread_seen;
        g_log_level = m.Level;
    }
}
static uint32_t g_invite_n;
static void on_invite(uint32_t va) {
    G_EOS_Lobby_LobbyInviteAcceptedCallbackInfo i;
    memcpy(&i, isaac_g(va), sizeof i);
    ++g_invite_n;
    CHECK(i.ClientData == 0x1234u && !strcmp(gs(i.InviteId), "inv") && !strcmp(gs(i.LobbyId), "lob"));
    CHECK(i.LocalUserId == handle_guest(K_EOS_ProductUserId, g_u1));
    CHECK(i.TargetUserId == handle_guest(K_EOS_ProductUserId, g_u2) && i.LocalUserId != i.TargetUserId);
}
static uint32_t g_peer_n;
static void on_peer(uint32_t va) {
    G_EOS_P2P_OnIncomingConnectionRequestInfo i;
    memcpy(&i, isaac_g(va), sizeof i);
    EOS_P2P_SocketId s;
    memcpy(&s, isaac_g(i.SocketId), sizeof s);
    ++g_peer_n;
    CHECK(i.ClientData == 0x77u && s.ApiVersion == 1 && !strcmp(s.SocketName, "KAGE"));
}

/* --------------------------------------------------------------- tests --- */

static uint32_t g_platform, g_lobby, g_p2p, g_auth, g_presence_if;

static void test_strings(void) {
    uint32_t s = call(I(EResult_ToString_4), 1, 0u);
    CHECK(!strcmp(gs(s), "EOS_Success"));
    CHECK(call(I(EResult_ToString_4), 1, 0u) == s);
    CHECK(!strcmp(gs(call(I(EResult_ToString_4), 1, (uint32_t)EOS_InvalidUser)), "EOS_InvalidUser"));

    static const uint8_t bytes[5] = { 0x00, 0x7f, 0x80, 0xff, 0x1a };
    uint32_t in = put(bytes, 5), n = PUT((uint32_t){ 1 }), out = put((char[16]){ 0 }, 16);
    CHECK(call(I(ByteArray_ToString_16), 4, in, 5u, out, n) == (uint32_t)EOS_LimitExceeded);
    CHECK(isaac_r32(n) == 11);             /* the game sizes its buffer this way */
    CHECK(call(I(ByteArray_ToString_16), 4, in, 5u, out, n) == 0);
    CHECK(!strcasecmp(gs(out), "007F80FF1A"));
}

static void test_ids(void) {
    uint32_t text = str("0123456789abcdef0123456789abcdef");
    uint32_t a = call(I(EpicAccountId_FromString_4), 1, text), b = call(I(EpicAccountId_FromString_4), 1, text);
    uint32_t c = call(I(EpicAccountId_FromString_4), 1, str("0123456789abcdef0123456789abcde0"));
    CHECK(a && a == b && c && c != a);
    CHECK(call(I(EpicAccountId_IsValid_4), 1, a) == 1 && call(I(EpicAccountId_IsValid_4), 1, 0u) == 0);
    uint32_t n = PUT((int32_t){ 33 }), out = put((char[40]){ 0 }, 40);
    CHECK(call(I(EpicAccountId_ToString_12), 3, a, out, n) == 0 && isaac_r32(n) == 33);
    CHECK(!strcmp(gs(out), gs(text)));
    uint32_t p = handle_guest(K_EOS_ProductUserId, g_u1);
    isaac_w32(n, 33);
    CHECK(call(I(ProductUserId_ToString_12), 3, p, out, n) == 0 && !strcmp(gs(out), "00020000000000000000000000000001"));
}

static void test_handles(void) {
    char objs[600];
    uint32_t g[600];
    for (int i = 0; i < 600; ++i) g[i] = handle_acquire(K_EOS_HLobbySearch, &objs[i]);
    for (int i = 0; i < 600; ++i) CHECK(handle_host(K_EOS_HLobbySearch, g[i]) == &objs[i]);
    CHECK(handle_guest(K_EOS_HLobbySearch, &objs[5]) == g[5]);
    CHECK(handle_guest(K_EOS_HLobbyDetails, &objs[5]) != g[5]);
    CHECK(handle_host(K_EOS_HLobbyDetails, g[5]) == NULL);
    CHECK(handle_guest(K_EOS_HLobbySearch, NULL) == 0 && handle_host(K_EOS_HLobbySearch, 0) == NULL);
    for (int i = 0; i < 600; i += 2) CHECK(handle_release(K_EOS_HLobbySearch, g[i]) == &objs[i]);
    for (int i = 0; i < 600; ++i) CHECK(handle_host(K_EOS_HLobbySearch, g[i]) == (i & 1 ? &objs[i] : NULL));
    CHECK(handle_release(K_EOS_HLobbySearch, g[0]) == NULL);
    uint32_t again = handle_acquire(K_EOS_HLobbySearch, &objs[0]);
    CHECK(again != g[0] && handle_host(K_EOS_HLobbySearch, g[0]) == NULL);
    CHECK(handle_acquire(K_EOS_HLobbySearch, &objs[0]) == again);           /* two owners */
    CHECK(handle_release(K_EOS_HLobbySearch, again) == &objs[0]);
    CHECK(handle_host(K_EOS_HLobbySearch, again) == &objs[0]);
    CHECK(handle_release(K_EOS_HLobbySearch, again) == &objs[0]);
    CHECK(handle_host(K_EOS_HLobbySearch, again) == NULL);
    for (int i = 1; i < 600; i += 2) handle_release(K_EOS_HLobbySearch, g[i]);
}

static void test_create(void) {
    G_EOS_Platform_Options o = { .ApiVersion = 14 };
    CHECK(call(I(Platform_Create_4), 1, 0u) == 0);
    CHECK(call(I(Platform_Create_4), 1, PUT(o)) == 0);       /* no product id */
    CHECK(strstr(g_log, "EOS_Platform_Create failed") != NULL);

    uint32_t out = PUT((uint32_t){ 0 });
    CHECK(call(I(IntegratedPlatform_CreateIntegratedPlatformOptionsContainer_8), 2,
               PUT((G_EOS_IntegratedPlatform_CreateIntegratedPlatformOptionsContainerOptions){ 1 }), out) == 0);
    uint32_t box = isaac_r32(out);
    CHECK(box != 0);
    /* As the game passes it at 0x00a7deb5. */
    uint32_t steam = PUT((G_EOS_IntegratedPlatform_Steam_Options){ .ApiVersion = 3, .SteamMajorVersion = 1, .SteamMinorVersion = 61 });
    uint32_t opt = PUT((G_EOS_IntegratedPlatform_Options){ .ApiVersion = 1, .Type = str("STEAM"),
                       .Flags = EOS_IPMF_LibraryManagedByApplication, .InitOptions = steam });
    CHECK(call(I(IntegratedPlatformOptionsContainer_Add_8), 2, box,
               PUT((G_EOS_IntegratedPlatformOptionsContainer_AddOptions){ 1, opt })) == 0);
    CHECK(strstr(g_log, "dlopen") == NULL);

    o.ProductId = str("testproduct");
    o.SandboxId = str("testsandbox");
    o.DeploymentId = str("testdeployment");
    o.ClientCredentials.ClientId = str("testclient");
    o.ClientCredentials.ClientSecret = str("testsecret");
    o.Flags = EOS_PF_WINDOWS_ENABLE_OVERLAY_OPENGL;
    o.CacheDirectory = str("C:\\Temp\\");
    o.IntegratedPlatformOptionsContainerHandle = box;
    setenv("ISAAC_EOS", "0", 1);
    CHECK(call(I(Platform_Create_4), 1, PUT(o)) == 0);
    unsetenv("ISAAC_EOS");
    g_platform = call(I(Platform_Create_4), 1, PUT(o));
    CHECK(g_platform != 0);
    call(I(IntegratedPlatformOptionsContainer_Release_4), 1, box);
    CHECK(handle_host(K_EOS_HIntegratedPlatformOptionsContainer, box) == NULL);
}

static void test_interfaces(void) {
    const isaac_shim_fn get[] = { I(Platform_GetLobbyInterface_4), I(Platform_GetP2PInterface_4), I(Platform_GetAuthInterface_4),
        I(Platform_GetPresenceInterface_4), I(Platform_GetConnectInterface_4), I(Platform_GetFriendsInterface_4),
        I(Platform_GetUIInterface_4), I(Platform_GetUserInfoInterface_4), I(Platform_GetIntegratedPlatformInterface_4) };
    uint32_t h[9];
    for (int i = 0; i < 9; ++i) {
        h[i] = call(get[i], 1, g_platform);
        CHECK(h[i] && h[i] == call(get[i], 1, g_platform));
        for (int j = 0; j < i; ++j) CHECK(h[i] != h[j]);
        CHECK(call(get[i], 1, 0u) == 0);
    }
    g_lobby = h[0]; g_p2p = h[1]; g_auth = h[2]; g_presence_if = h[3];
}

static uint32_t attribute(uint32_t type, G_EOS_Lobby_AttributeData d) {
    d.ApiVersion = 1;
    d.Key = str("bucket");
    d.ValueType = type;
    return PUT(d);
}

static void test_search_and_completion(void) {
    uint32_t out = PUT((uint32_t){ 0 });
    CHECK(call(I(Lobby_CreateLobbySearch_12), 3, g_lobby, PUT((G_EOS_Lobby_CreateLobbySearchOptions){ 1, 10 }), out) == 0);
    uint32_t s = isaac_r32(out);
    CHECK(s != 0);
    G_EOS_Lobby_AttributeData d[4] = { 0 };
    d[EOS_AT_BOOLEAN].Value.AsBool = 1;
    d[EOS_AT_INT64].Value.AsInt64 = -5000000000ll;
    d[EOS_AT_DOUBLE].Value.AsDouble = 1.5;
    d[EOS_AT_STRING].Value.AsUtf8 = str("KAGE_EOS_LOBBY_BUCKET_ID");
    for (uint32_t t = 0; t < 4; ++t)
        CHECK(call(I(LobbySearch_SetParameter_8), 2, s,
                   PUT((G_EOS_LobbySearch_SetParameterOptions){ 1, attribute(t, d[t]), EOS_CO_EQUAL })) == 0);
    CHECK(call(I(LobbySearch_SetParameter_8), 2, s, 0u) == (uint32_t)EOS_InvalidParameters);
    CHECK(call(I(LobbySearch_GetSearchResultCount_8), 2, s, PUT((G_EOS_LobbySearch_GetSearchResultCountOptions){ 1 })) == 0);
    isaac_w32(out, 0xAAAA5555u);
    CHECK(call(I(LobbySearch_CopySearchResultByIndex_12), 3, s, PUT((G_EOS_LobbySearch_CopySearchResultByIndexOptions){ 1, 0 }), out) != 0);
    CHECK(isaac_r32(out) == 0xAAAA5555u);  /* the SDK left it alone, so do we */

    /* The real SDK completes this in Tick: with an error, as nobody is logged in. */
    g_guest_fn[0] = on_result;
    call(I(LobbySearch_Find_16), 4, s, PUT((G_EOS_LobbySearch_FindOptions){ 1, handle_guest(K_EOS_ProductUserId, g_u1) }), 0xC0FFEEu, FN(0));
    CHECK(g_got_n == 0 && g_callbacks != NULL);
    for (int i = 0; i < 200 && !g_got_n; ++i) { call(I(Platform_Tick_4), 1, g_platform); usleep(5000); }
    CHECK(g_got_n == 1 && g_got_data == 0xC0FFEEu && g_got_result != 0);
    CHECK(g_callbacks == NULL);

    call(I(LobbySearch_Release_4), 1, s);
    CHECK(call(I(LobbySearch_SetLobbyId_8), 2, s, PUT((G_EOS_LobbySearch_SetLobbyIdOptions){ 1, str("x") })) == (uint32_t)EOS_InvalidParameters);
}

/* Every request the game makes that the real SDK refuses locally for want of a
 * login: each must come back through the guest's callback, once, with its data. */
static uint32_t g_seen_mask;
static void on_refused(uint32_t va) {
    const uint32_t i = isaac_r32(va + 4u) - 0x100u;
    CHECK(isaac_r32(va) != 0 && isaac_r32(va) != (uint32_t)EOS_IncompatibleVersion);
    CHECK(i < 32 && !(g_seen_mask >> i & 1u));
    g_seen_mask |= 1u << i;
}
static void test_refused_requests(void) {
    const uint32_t me = call(I(EpicAccountId_FromString_4), 1, str("0123456789abcdef0123456789abcdef"));
    const uint32_t u = handle_guest(K_EOS_ProductUserId, g_u1), key = str("x");
    const uint32_t connect = call(I(Platform_GetConnectInterface_4), 1, g_platform), ui = call(I(Platform_GetUIInterface_4), 1, g_platform),
                   friends = call(I(Platform_GetFriendsInterface_4), 1, g_platform), info = call(I(Platform_GetUserInfoInterface_4), 1, g_platform);
    const struct { isaac_shim_fn fn; uint32_t on, options; } q[] = {
        { I(Lobby_CreateLobby_16), g_lobby, PUT((G_EOS_Lobby_CreateLobbyOptions){ .ApiVersion = 10, .LocalUserId = u, .MaxLobbyMembers = 4, .bAllowInvites = 1, .bPresenceEnabled = 1, .BucketId = key }) },
        { I(Lobby_JoinLobby_16), g_lobby, PUT((G_EOS_Lobby_JoinLobbyOptions){ .ApiVersion = 5, .LocalUserId = u }) },
        { I(Lobby_LeaveLobby_16), g_lobby, PUT((G_EOS_Lobby_LeaveLobbyOptions){ 1, u, key }) },
        { I(Lobby_UpdateLobby_16), g_lobby, PUT((G_EOS_Lobby_UpdateLobbyOptions){ 1, 0 }) },
        { I(Presence_SetPresence_16), g_presence_if, PUT((G_EOS_Presence_SetPresenceOptions){ 1, me, 0 }) },
        { I(Presence_QueryPresence_16), g_presence_if, PUT((G_EOS_Presence_QueryPresenceOptions){ 1, me, me }) },
        { I(Auth_LinkAccount_16), g_auth, PUT((G_EOS_Auth_LinkAccountOptions){ .ApiVersion = 1 }) },
        { I(Auth_Logout_16), g_auth, PUT((G_EOS_Auth_LogoutOptions){ 1, me }) },
        { I(Connect_Logout_16), connect, PUT((G_EOS_Connect_LogoutOptions){ 1, u }) },
        { I(Connect_CreateUser_16), connect, PUT((G_EOS_Connect_CreateUserOptions){ 1, 0 }) },
        { I(Connect_QueryExternalAccountMappings_16), connect, PUT((G_EOS_Connect_QueryExternalAccountMappingsOptions){ 1, u, EOS_EAT_STEAM, PUT(key), 1 }) },
        { I(Connect_QueryProductUserIdMappings_16), connect, PUT((G_EOS_Connect_QueryProductUserIdMappingsOptions){ 2, u, 0, PUT(u), 1 }) },
        { I(UI_ShowFriends_16), ui, PUT((G_EOS_UI_ShowFriendsOptions){ 1, me }) },
        { I(UI_ShowBlockPlayer_16), ui, PUT((G_EOS_UI_ShowBlockPlayerOptions){ 1, me, me }) },
        { I(UI_ShowNativeProfile_16), ui, PUT((G_EOS_UI_ShowNativeProfileOptions){ 1, me, me }) },
        { I(Friends_QueryFriends_16), friends, PUT((G_EOS_Friends_QueryFriendsOptions){ 1, me }) },
        { I(UserInfo_QueryUserInfoByExternalAccount_16), info, PUT((G_EOS_UserInfo_QueryUserInfoByExternalAccountOptions){ 1, me, key, EOS_EAT_STEAM }) },
    };
    const uint32_t n = sizeof q / sizeof q[0], all = (1u << n) - 1u;
    g_guest_fn[5] = on_refused;
    for (uint32_t i = 0; i < n; ++i) call(q[i].fn, 4, q[i].on, q[i].options, 0x100u + i, FN(5));
    for (int i = 0; i < 400 && g_seen_mask != all; ++i) { call(I(Platform_Tick_4), 1, g_platform); usleep(5000); }
    CHECK(g_seen_mask == all && g_callbacks == NULL);

    CHECK(call(I(Presence_HasPresence_8), 2, g_presence_if, PUT((G_EOS_Presence_HasPresenceOptions){ 1, me, me })) == 0);
    CHECK(call(I(Friends_GetFriendsCount_8), 2, friends, PUT((G_EOS_Friends_GetFriendsCountOptions){ 1, me })) == 0);
    CHECK(call(I(Friends_GetFriendAtIndex_8), 2, friends, PUT((G_EOS_Friends_GetFriendAtIndexOptions){ 1, me, 0 })) == 0);
    CHECK(call(I(Connect_GetExternalAccountMapping_8), 2, connect,
               PUT((G_EOS_Connect_GetExternalAccountMappingsOptions){ 1, u, EOS_EAT_STEAM, key })) == 0);
    uint32_t out = PUT((uint32_t){ 0 });
    CHECK(call(I(Auth_CopyUserAuthToken_16), 4, g_auth, PUT((G_EOS_Auth_CopyUserAuthTokenOptions){ 1 }), me, out) == (uint32_t)EOS_NotFound);
}

static void test_notifications(void) {
    g_guest_fn[1] = on_invite;
    g_guest_fn[2] = on_peer;
    uint32_t lo = call(I(Lobby_AddNotifyLobbyInviteAccepted_16), 4, g_lobby, PUT((G_EOS_Lobby_AddNotifyLobbyInviteAcceptedOptions){ 1 }), 0x1234u, FN(1));
    uint32_t hi = g_state.EDX;
    CHECK((lo | hi) != 0 && g_callbacks);
    EOS_Lobby_LobbyInviteAcceptedCallbackInfo info = { g_callbacks, "inv", g_u1, g_u2, "lob" };
    CpuState cpu = g_state;
    cpu.ESP = STACK_TOP - 0x1000u;
    g_cpu = &cpu;
    cb_EOS_Lobby_OnLobbyInviteAcceptedCallback(&info);
    cb_EOS_Lobby_OnLobbyInviteAcceptedCallback(&info);       /* a notification keeps its record */
    g_cpu = NULL;
    CHECK(g_invite_n == 2 && g_callbacks);
    call(I(Lobby_RemoveNotifyLobbyInviteAccepted_12), 3, g_lobby, lo, hi);
    CHECK(g_callbacks == NULL);

    EOS_P2P_SocketId sock = { 1, "KAGE" };
    lo = call(I(P2P_AddNotifyPeerConnectionRequest_16), 4, g_p2p,
              PUT((G_EOS_P2P_AddNotifyPeerConnectionRequestOptions){ 1, handle_guest(K_EOS_ProductUserId, g_u1), PUT(sock) }), 0x77u, FN(2));
    hi = g_state.EDX;
    /* Without a login the SDK may refuse; then no record may be left behind. */
    CHECK(((lo | hi) != 0) == (g_callbacks != NULL));
    struct callback *r = callback_new("test", FN(2), 0x77u);
    EOS_P2P_OnIncomingConnectionRequestInfo pi = { r, g_u1, g_u2, &sock };
    g_cpu = &cpu;
    cb_EOS_P2P_OnIncomingConnectionRequestCallback(&pi);
    g_cpu = NULL;
    CHECK(g_peer_n == 1);
    callback_free(r);
    call(I(P2P_RemoveNotifyPeerConnectionRequest_12), 3, g_p2p, lo, hi);
    CHECK(g_callbacks == NULL);
}

static void *log_from_thread(void *arg) {
    EOS_LogMessage m = { "TestThread", "from another thread", EOS_LOG_Warning };
    for (int i = 0; i < 50; ++i) on_log(&m);
    return NULL;
}
static void test_logging(void) {
    g_guest_fn[3] = on_guest_log;
    CHECK(call(I(Logging_SetLogLevel_8), 2, 0x7fffffffu, (uint32_t)EOS_LOG_VeryVerbose) == 0);
    CHECK(call(I(Logging_SetCallback_4), 1, FN(3)) == 0);
    pthread_t t;
    pthread_create(&t, NULL, log_from_thread, NULL);
    pthread_join(t, NULL);
    CHECK(g_log_thread_seen == 0);
    /* Something the SDK itself complains about: a path where only a name may be. */
    EOS_HIntegratedPlatformOptionsContainer box = NULL;
    EOS_IntegratedPlatform_CreateIntegratedPlatformOptionsContainer(
        &(EOS_IntegratedPlatform_CreateIntegratedPlatformOptionsContainerOptions){ 1 }, &box);
    EOS_IntegratedPlatform_Steam_Options steam = { .ApiVersion = 3, .OverrideLibraryPath = "/x/y.dylib", .SteamMajorVersion = 1, .SteamMinorVersion = 61 };
    EOS_IntegratedPlatform_Options opt = { 1, EOS_IPT_Steam, EOS_IPMF_LibraryManagedByApplication, &steam };
    CHECK(EOS_IntegratedPlatformOptionsContainer_Add(box, &(EOS_IntegratedPlatformOptionsContainer_AddOptions){ 1, &opt }) == EOS_InvalidParameters);
    EOS_IntegratedPlatformOptionsContainer_Release(box);
    for (int i = 0; i < 20; ++i) { call(I(Platform_Tick_4), 1, g_platform); usleep(5000); }
    CHECK(g_log_thread_seen == 50 && g_log_level == EOS_LOG_Warning);
    CHECK(g_log_seen > 50);                /* the SDK's own */
    CHECK(call(I(Logging_SetLogLevel_8), 2, 0x7fffffffu, 0u) == 0);
}

static void test_packets(void) {
    EOS_P2P_SocketId sock = { 1, "KAGE" };
    G_EOS_P2P_SendPacketOptions so = { .ApiVersion = 3, .LocalUserId = handle_guest(K_EOS_ProductUserId, g_u1),
        .RemoteUserId = handle_guest(K_EOS_ProductUserId, g_u2), .SocketId = PUT(sock), .Channel = 7,
        .bAllowDelayedDelivery = 1, .Reliability = EOS_PR_ReliableOrdered };
    CHECK(call(I(P2P_SendPacket_8), 2, g_p2p, PUT(so)) != 0);          /* the real one: not logged in */
    G_EOS_P2P_ReceivePacketOptions ro = { .ApiVersion = 2, .LocalUserId = handle_guest(K_EOS_ProductUserId, g_u2),
        .RequestedChannel = put("\x07", 1) };
    uint32_t src = isaac_guest_alloc(1171), dst = isaac_guest_alloc(1171);
    uint32_t peer = PUT((uint32_t){ 0 }), osock = put(&(EOS_P2P_SocketId){ 0 }, 40), chan = put("\0", 1), n = PUT((uint32_t){ 0 });
    uint32_t sva = PUT(so), rva = PUT(ro);
    g_fake = 1;
    for (uint32_t len = 1; len <= EOS_P2P_MAX_PACKET_SIZE; ++len) {
        uint32_t from = src + (len & 1u);
        arc4random_buf(isaac_g(from), len);
        memset(isaac_g(dst), 0x5A, 1171);
        so.Data = from;
        ro.MaxDataSizeBytes = so.DataLengthBytes = len;
        memcpy(isaac_g(sva), &so, sizeof so);
        memcpy(isaac_g(rva), &ro, sizeof ro);
        CHECK(call(I(P2P_SendPacket_8), 2, g_p2p, sva) == 0 && g_send_data == isaac_g(from));
        CHECK(call(I(P2P_ReceivePacket_28), 7, g_p2p, rva, peer, osock, chan, dst, n) == 0);
        CHECK(isaac_r32(n) == len && !memcmp(isaac_g(from), isaac_g(dst), len) && isaac_r8(dst + len) == 0x5A);
        CHECK(isaac_r32(peer) == so.LocalUserId && isaac_r8(chan) == 7 && !strcmp(gs(osock + 4), "KAGE"));
    }
    g_wire_n = 0;
    isaac_w32(peer, 0x11u);
    CHECK(call(I(P2P_ReceivePacket_28), 7, g_p2p, rva, peer, osock, chan, dst, n) == (uint32_t)EOS_NotFound);
    CHECK(isaac_r32(peer) == 0x11u);
    g_fake = 0;
    isaac_guest_free(src);
    isaac_guest_free(dst);
}

static void test_copies(void) {
    const uint32_t live = g_live;
    uint32_t out = PUT((uint32_t){ 0x99u });
    g_fake = 1;
    uint32_t bad = PUT((G_EOS_Lobby_CopyLobbyDetailsHandleOptions){ 1, str("other"), 0 });
    CHECK(call(I(Lobby_CopyLobbyDetailsHandle_12), 3, g_lobby, bad, out) == (uint32_t)EOS_NotFound && isaac_r32(out) == 0x99u);
    uint32_t good = PUT((G_EOS_Lobby_CopyLobbyDetailsHandleOptions){ 1, str("lobby-1"), 0 });
    CHECK(call(I(Lobby_CopyLobbyDetailsHandle_12), 3, g_lobby, good, out) == 0);
    uint32_t details = isaac_r32(out);

    CHECK(call(I(LobbyDetails_CopyInfo_12), 3, details, PUT((G_EOS_LobbyDetails_CopyInfoOptions){ 1 }), out) == 0);
    G_EOS_LobbyDetails_Info i;
    memcpy(&i, isaac_g(isaac_r32(out)), sizeof i);
    CHECK(i.ApiVersion == 3 && !strcmp(gs(i.LobbyId), "lobby-1") && i.LobbyOwnerUserId == handle_guest(K_EOS_ProductUserId, g_u2));
    CHECK(i.PermissionLevel == EOS_LPL_INVITEONLY && i.AvailableSlots == 2 && i.MaxMembers == 4 && i.bAllowInvites == 1);
    CHECK(!strcmp(gs(i.BucketId), "bucket") && i.bAllowHostMigration == 1 && i.bRTCRoomEnabled == 0 && i.bAllowJoinById == 1);
    CHECK(i.bRejoinAfterKickRequiresInvite == 0 && i.bPresenceEnabled == 1 && i.AllowedPlatformIdsCount == 3);
    CHECK(!memcmp(isaac_g(i.AllowedPlatformIds), k_platforms, sizeof k_platforms));
    CHECK(g_released == 1 && g_live == live + 1);
    call(I(LobbyDetails_Info_Release_4), 1, isaac_r32(out));
    CHECK(g_live == live);

    uint32_t key = PUT((G_EOS_LobbyDetails_CopyAttributeByKeyOptions){ 1, str("key") });
    for (int t = 0; t < 4; ++t) {
        g_attr_data.ValueType = (EOS_ELobbyAttributeType)t;
        if (t == EOS_AT_BOOLEAN) g_attr_data.Value.AsBool = 1;
        if (t == EOS_AT_INT64) g_attr_data.Value.AsInt64 = -1234567890123ll;
        if (t == EOS_AT_DOUBLE) g_attr_data.Value.AsDouble = -0.1;
        if (t == EOS_AT_STRING) g_attr_data.Value.AsUtf8 = "value";
        CHECK(call(I(LobbyDetails_CopyAttributeByKey_12), 3, details, key, out) == 0);
        G_EOS_Lobby_Attribute a;
        G_EOS_Lobby_AttributeData d;
        memcpy(&a, isaac_g(isaac_r32(out)), sizeof a);
        memcpy(&d, isaac_g(a.Data), sizeof d);
        CHECK(a.Visibility == EOS_LAT_PRIVATE && !strcmp(gs(d.Key), "key") && d.ValueType == (uint32_t)t);
        if (t == EOS_AT_BOOLEAN) CHECK(d.Value.AsBool == 1);
        if (t == EOS_AT_INT64) CHECK(d.Value.AsInt64 == -1234567890123ll);
        if (t == EOS_AT_DOUBLE) CHECK(d.Value.AsDouble == -0.1);
        if (t == EOS_AT_STRING) CHECK(!strcmp(gs(d.Value.AsUtf8), "value"));
        call(I(Lobby_Attribute_Release_4), 1, isaac_r32(out));
    }

    uint32_t me = call(I(EpicAccountId_FromString_4), 1, str("0123456789abcdef0123456789abcdef"));
    CHECK(call(I(Presence_CopyPresence_12), 3, g_presence_if, PUT((G_EOS_Presence_CopyPresenceOptions){ 3, me, me }), out) == 0);
    G_EOS_Presence_Info p;
    G_EOS_Presence_DataRecord r[2];
    memcpy(&p, isaac_g(isaac_r32(out)), sizeof p);
    memcpy(r, isaac_g(p.Records), sizeof r);
    CHECK(p.Status == EOS_PS_Away && p.UserId == me && !strcmp(gs(p.ProductId), "p") && p.ProductVersion == 0);
    CHECK(!strcmp(gs(p.RichText), "Basement \xE2\x98\xA0") && p.RecordsCount == 2 && !strcmp(gs(p.IntegratedPlatform), "STEAM"));
    CHECK(!strcmp(gs(r[0].Key), "KAGE_PRESENCE_LOBBY_ID") && !strcmp(gs(r[0].Value), "abc") && r[1].Value && !*gs(r[1].Value));
    call(I(Presence_Info_Release_4), 1, isaac_r32(out));
    call(I(Presence_Info_Release_4), 1, 0u);
    CHECK(g_live == live && g_released == 6);

    call(I(LobbyDetails_Release_4), 1, details);
    call(I(LobbyDetails_Release_4), 1, details);             /* dead by now */
    CHECK(g_details_released == 1);
    g_fake = 0;
}

static void test_login(void) {
    g_guest_fn[4] = on_login;
    g_got_n = 0;
    g_fake = 1;
    uint32_t cred = PUT((G_EOS_Auth_Credentials){ .ApiVersion = 4, .Token = str("not-a-token"),
        .Type = EOS_LCT_ExternalAuth, .ExternalType = EOS_ECT_STEAM_SESSION_TICKET });
    call(I(Auth_Login_16), 4, g_auth, PUT((G_EOS_Auth_LoginOptions){ .ApiVersion = 3, .Credentials = cred,
         .ScopeFlags = EOS_AS_Presence, .LoginFlags = 0x100000002ull }), 0xABCDu, FN(4));
    CpuState cpu = g_state;
    cpu.ESP = STACK_TOP - 0x1000u;
    g_cpu = &cpu;
    EOS_Auth_PinGrantInfo pin = { 2, "PIN1", "https://example.invalid", 600, NULL };
    EOS_Auth_LoginCallbackInfo info = { .ResultCode = EOS_Auth_PinGrantCode, .ClientData = g_login_cd, .PinGrantInfo = &pin };
    g_login_cb(&info);
    CHECK(g_got_n == 1 && g_login.ResultCode == EOS_Auth_PinGrantCode && g_login.ClientData == 0xABCDu);
    CHECK(!strcmp(g_pin, "PIN1") && !strcmp(g_uri, "https://example.invalid") && g_callbacks != NULL);
    char token;
    info = (EOS_Auth_LoginCallbackInfo){ .ResultCode = EOS_InvalidUser, .ClientData = g_login_cd,
                                         .ContinuanceToken = (EOS_ContinuanceToken)(void *)&token };
    g_login_cb(&info);
    g_cpu = NULL;
    g_fake = 0;
    CHECK(g_got_n == 2 && g_login.PinGrantInfo == 0 && g_callbacks == NULL);
    CHECK(handle_host(K_EOS_ContinuanceToken, g_login.ContinuanceToken) == &token);
}

/* Option shapes the SDK gives no way to read back. */
static void test_options(void) {
    struct arena a; a.used = 0; a.big = NULL;
    uint32_t ids[300], names[300];
    for (int i = 0; i < 300; ++i) {
        char s[24];
        snprintf(s, sizeof s, "7656%d", i);
        names[i] = str(s);
        ids[i] = handle_guest(K_EOS_ProductUserId, i & 1 ? g_u1 : g_u2);
    }
    G_EOS_Connect_QueryExternalAccountMappingsOptions ge = { 1, ids[1], EOS_EAT_STEAM, put(names, sizeof names), 300 };
    EOS_Connect_QueryExternalAccountMappingsOptions he;
    g2h_EOS_Connect_QueryExternalAccountMappingsOptions(&he, &ge, &a);
    CHECK(he.LocalUserId == g_u1 && he.AccountIdType == EOS_EAT_STEAM && he.ExternalAccountIdCount == 300);
    CHECK(!strcmp(he.ExternalAccountIds[0], "76560") && !strcmp(he.ExternalAccountIds[299], "7656299") && a.big);
    G_EOS_Connect_QueryProductUserIdMappingsOptions gp = { 2, ids[1], 0, put(ids, sizeof ids), 300 };
    EOS_Connect_QueryProductUserIdMappingsOptions hp;
    g2h_EOS_Connect_QueryProductUserIdMappingsOptions(&hp, &gp, &a);
    CHECK(hp.ProductUserIds[0] == g_u2 && hp.ProductUserIds[299] == g_u1);

    G_EOS_Presence_DataRecord gr[2] = { { 1, str("k0"), str("v0") }, { 1, str("k1"), 0 } };
    G_EOS_PresenceModification_SetDataOptions gd = { 1, 2, put(gr, sizeof gr) };
    EOS_PresenceModification_SetDataOptions hd;
    g2h_EOS_PresenceModification_SetDataOptions(&hd, &gd, &a);
    CHECK(hd.RecordsCount == 2 && !strcmp(hd.Records[0].Value, "v0") && !strcmp(hd.Records[1].Key, "k1") && !hd.Records[1].Value);

    G_EOS_Lobby_LocalRTCOptions rtc = { .ApiVersion = 1, .Flags = 3, .bLocalAudioDeviceInputStartsMuted = 1 };
    G_EOS_Lobby_CreateLobbyOptions gc = { .ApiVersion = 10, .LocalUserId = ids[0], .MaxLobbyMembers = 4,
        .PermissionLevel = EOS_LPL_INVITEONLY, .bPresenceEnabled = 1, .bAllowInvites = 1, .BucketId = str("b"),
        .LocalRTCOptions = PUT(rtc), .bEnableJoinById = 1, .AllowedPlatformIds = put(k_platforms, 12),
        .AllowedPlatformIdsCount = 3, .RTCRoomJoinActionType = 1 };
    EOS_Lobby_CreateLobbyOptions hc;
    g2h_EOS_Lobby_CreateLobbyOptions(&hc, &gc, &a);
    CHECK(hc.ApiVersion == 10 && hc.LocalUserId == g_u2 && hc.MaxLobbyMembers == 4 && hc.PermissionLevel == EOS_LPL_INVITEONLY);
    CHECK(!strcmp(hc.BucketId, "b") && !hc.LobbyId && hc.bEnableJoinById == 1 && hc.AllowedPlatformIds[2] == 0xFFFFFFFFu);
    CHECK(hc.LocalRTCOptions->Flags == 3 && hc.LocalRTCOptions->bLocalAudioDeviceInputStartsMuted == 1 && !hc.LocalRTCOptions->Reserved);
    CHECK((int)hc.RTCRoomJoinActionType == 1);

    G_EOS_Platform_Options go = { .ApiVersion = 14, .ProductId = str("p"), .ClientCredentials = { str("id"), str("secret") },
        .Flags = 0x100000040ull, .RTCOptions = PUT((G_EOS_Platform_RTCOptions){ 3, 0x1000u, 1, 0 }),
        .TaskNetworkTimeoutSeconds = PUT((double){ 2.5 }) };
    EOS_Platform_Options ho;
    g_log[0] = 0;
    g2h_EOS_Platform_Options(&ho, &go, &a);
    CHECK(!strcmp(ho.ClientCredentials.ClientSecret, "secret") && ho.Flags == 0x100000040ull && *ho.TaskNetworkTimeoutSeconds == 2.5);
    CHECK(ho.RTCOptions->PlatformSpecificOptions == NULL && (int)ho.RTCOptions->BackgroundMode == 1);
    CHECK(strstr(g_log, "EOS_Platform_RTCOptions.PlatformSpecificOptions") != NULL);
    arena_free(&a);
}

int main(void) {
    if (mmap((void *)ISAAC_MEM_BASE, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED ||
        mprotect(isaac_g(0x01000000u), 0x01000000u, PROT_READ | PROT_WRITE) || mprotect(isaac_g(HEAP), HEAP_END - HEAP, PROT_READ | PROT_WRITE)) {
        perror("guest memory");
        return 2;
    }
    printf("SDK %s\n", EOS_GetVersion());
    /* Allocators the SDK would crash on if they reached it. */
    G_EOS_InitializeOptions io = { .ApiVersion = 4, .AllocateMemoryFunction = 0x401000u, .ReallocateMemoryFunction = 0x401010u,
        .ReleaseMemoryFunction = 0x401020u, .ProductName = str("test"), .ProductVersion = str("1.0") };
    CHECK(call(I(Initialize_4), 1, PUT(io)) == 0);
    CHECK(strstr(g_log, "AllocateMemoryFunction") != NULL && strstr(g_log, "WARNING") == NULL);
    g_u1 = EOS_ProductUserId_FromString("00020000000000000000000000000001");
    g_u2 = EOS_ProductUserId_FromString("00020000000000000000000000000002");
    test_strings();
    test_ids();
    test_handles();
    const uint32_t live = g_live;          /* the cached result names */
    test_create();
    if (g_platform) {
        test_interfaces();
        test_search_and_completion();
        test_refused_requests();
        test_notifications();
        test_logging();
        test_packets();
        test_copies();
        test_login();
        test_options();
        callback_new("pending at release", FN(0), 0);
        call(I(Platform_Release_4), 1, g_platform);
        CHECK(g_callbacks == NULL && handle_host(K_EOS_HPlatform, g_platform) == NULL && handle_host(K_EOS_HLobby, g_lobby) == NULL);
        CHECK(handle_host(K_EOS_ProductUserId, handle_guest(K_EOS_ProductUserId, g_u1)) == g_u1);
    }
    CHECK(call(I(Shutdown_0), 0) == 0);
    CHECK(g_live == live);
    int left = 0;
    for (int32_t i = 0; i < g_handle_n; ++i) left += g_handles[i].host != NULL;
    CHECK(left == 0);
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
