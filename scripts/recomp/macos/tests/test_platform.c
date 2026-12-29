/* test_platform.c -- mac_fs.c, mac_audio.c and mac_curl.c driven the way the
 * lifted game drives them: guest memory at its real base, arguments on a guest
 * stack, results in EAX. Built and run by test_platform.sh.
 *
 *   test_platform files    a made-up game folder: every write, delete and move
 *   test_platform game     the installed game: reads, listings, and a checksum
 *                          of the whole folder before and after
 *   test_platform audio    a quiet 0.2 s tone, streamed
 *   test_platform curl     https://example.com; an upload to $TEST_UPLOAD_URL
 */
#include "isaac_host.h"
#include "shim_decls.h"
#include "mac_platform.h"
#include "../src/mac_audio.c"        /* for on_event, which a CoreAudio thread calls */

#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* the Lua DLL's CRT imports, which the exe's shim_decls.h does not have */
#define LUA_IMPORTS(X) X(stdio__fgets) X(stdio__getc) X(stdio__feof) X(stdio__ferror) X(stdio__clearerr) X(stdio__freopen) \
    X(stdio___ftelli64) X(stdio__tmpfile) X(stdio__tmpnam) X(stdio___popen) X(stdio__rewind) X(filesystem__rename)
#define X(n) void imp_api_ms_win_crt_##n(CpuState *restrict cpu);
LUA_IMPORTS(X)
#undef X
int isaac_fs_exists_guest_path(uint32_t va);

static int g_checks, g_bad;
#define CHECK(c, ...) do { ++g_checks; if (!(c)) { ++g_bad; \
    printf("FAIL %s:%d %s ", __FILE__, __LINE__, #c); printf(" " __VA_ARGS__); printf("\n"); } } while (0)

/* -------------------------------------------- the guest around the shims ---- */

void isaac_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("    ", stdout); vprintf(fmt, ap); putchar('\n');
    va_end(ap);
}
static uint32_t g_heap = ISAAC_HEAP_VA;
static int g_blocks;
uint32_t isaac_guest_alloc(uint32_t n) { uint32_t p = g_heap; g_heap += (n + 31u) & ~15u; ++g_blocks; return p; }
void isaac_guest_free(uint32_t p) { if (p) --g_blocks; }
uint32_t isaac_snd_lazy_source(isaac_cpu *cpu, uint32_t va, uint32_t n) { return va; }
double emscripten_get_now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
/* plain text formats only, which is all the test prints */
isaac_import isaac_imports[1];
const unsigned isaac_import_count = 0;
static struct { const char *name; isaac_shim_fn fn; } g_tokens[16];
static unsigned g_ntokens;
uint32_t isaac_native_token(const char *name, isaac_shim_fn fn, uint16_t arg_bytes) {
    for (unsigned i = 0; i < g_ntokens; ++i) if (!strcmp(g_tokens[i].name, name)) return ISAAC_NTOKEN_BASE + i * 16u;
    g_tokens[g_ntokens].name = name; g_tokens[g_ntokens].fn = fn;
    return ISAAC_NTOKEN_BASE + g_ntokens++ * 16u;
}
void isaac_guest_call(uint32_t va, isaac_cpu *cpu) { g_tokens[(va - ISAAC_NTOKEN_BASE) / 16u].fn(cpu); }
uint32_t isaac_guest_callv(const isaac_cpu *cpu, uint32_t fn, uint32_t ecx, unsigned n, const uint32_t *a) {
    CpuState sub = *cpu;
    sub.ESP = (cpu->ESP - 0x400u) & ~15u;
    while (n--) { sub.ESP -= 4u; isaac_w32(sub.ESP, a[n]); }
    sub.ESP -= 4u; isaac_w32(sub.ESP, 0); sub.ECX = ecx;
    isaac_guest_call(fn, &sub);
    return sub.EAX;
}

static CpuState g_cpu;
static uint32_t call_(isaac_shim_fn fn, unsigned n, const uint32_t *a) {
    g_cpu.ESP = ISAAC_STACK_TOP_VA - 0x1000u;
    for (unsigned i = 0; i < n; ++i) isaac_w32(g_cpu.ESP + 4u + 4u * i, a[i]);
    fn(&g_cpu);
    return g_cpu.EAX;
}
#define CALL(fn, ...) call_(fn, sizeof((uint32_t[]){ __VA_ARGS__ }) / 4u, (uint32_t[]){ __VA_ARGS__ })
static uint32_t S(const char *s) {                    /* a guest string, from a ring */
    static uint32_t ring, at;
    size_t n = strlen(s) + 2;
    if (!ring) ring = isaac_guest_alloc(1u << 20);
    if (at + n > 1u << 20) at = 0;
    uint32_t va = ring + at;
    memcpy(isaac_g(va), s, n - 1); *(char *)isaac_g(va + (uint32_t)n - 1u) = 0;
    at += (uint32_t)n;
    return va;
}
static uint32_t F(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint32_t last_error(void) { return isaac_r32(ISAAC_TEB_VA + 0x34u); }
static uint32_t guest_errno(void) { return isaac_r32(ISAAC_TEB_VA + 0x800u); }

#define fopen_(p, m)      CALL(imp_api_ms_win_crt_stdio__fopen, S(p), S(m))
#define fclose_(f)        CALL(imp_api_ms_win_crt_stdio__fclose, f)
#define fread_(d, s, n, f) CALL(imp_api_ms_win_crt_stdio__fread, d, s, n, f)
#define seek_(f, o, w)    CALL(imp_api_ms_win_crt_stdio___fseeki64, f, (uint32_t)(o), (uint32_t)((uint64_t)(o) >> 32), w)
#define attr_(p)          CALL(imp_kernel32__GetFileAttributesA, S(p))
#define remove_(p)        CALL(imp_api_ms_win_crt_filesystem__remove, S(p))
#define mkdir_(p)         CALL(imp_kernel32__CreateDirectoryA, S(p), 0)
#define move_(a, b, fl)   CALL(imp_kernel32__MoveFileExA, S(a), S(b), fl)
#define SAVE "C:\\Users\\isaac/Documents/My Games/Binding of Isaac Repentance+/"
#define NONE UINT32_MAX

static uint32_t g_buf;                                /* 16 MiB of guest memory */
static void put(const char *path, const char *mode, const char *text) {
    uint32_t f = fopen_(path, mode);
    CHECK(f, "%s", path);
    if (!f) return;
    CHECK(CALL(imp_api_ms_win_crt_stdio__fwrite, S(text), 1, (uint32_t)strlen(text), f) == strlen(text));
    CHECK(fclose_(f) == 0);
}
static const char *get(const char *path, const char *mode) {
    static char out[4096];
    uint32_t f = fopen_(path, mode);
    if (!f) return "(none)";
    uint32_t n = fread_(g_buf, 1, sizeof out - 1, f);
    memcpy(out, isaac_g(g_buf), n);
    out[n] = 0;
    fclose_(f);
    return out;
}
#define SAME(a, b) do { const char *x_ = (a); CHECK(!strcmp(x_, b), "got \"%s\"", x_); } while (0)

/* names of a listing, space-separated; '/' after a directory */
static char *list_a(const char *pattern) {
    static char out[65536];
    size_t n = 0;
    uint32_t h = CALL(imp_kernel32__FindFirstFileA, S(pattern), g_buf);
    out[0] = 0;
    if (h == NONE) return out;
    do n += (size_t)snprintf(out + n, sizeof out - n, "%s%s%s", n ? " " : "", (char *)isaac_g(g_buf + 0x2cu),
                             isaac_r32(g_buf) & 0x10u ? "/" : "");
    while (CALL(imp_kernel32__FindNextFileA, h, g_buf));
    CHECK(last_error() == 18u);
    CHECK(CALL(imp_kernel32__FindClose, h) == 1u);
    return out;
}

static void host_put(const char *dir, const char *rel, const char *text) {
    char p[PATH_MAX];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    for (char *s = p + 1; *s; ++s) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "w");
    if (!f) { perror(p); exit(2); }
    fputs(text, f);
    fclose(f);
}
/* sha256 over every path, type, size, mode, times and content below dir */
static void tree_hash(const char *dir, char hex[65], unsigned *files, uint64_t *bytes) {
    CC_SHA256_CTX c;
    char *paths[] = { (char *)dir, NULL };
    uint8_t md[32], *buf = malloc(1 << 20);
    CC_SHA256_Init(&c);
    *files = 0; *bytes = 0;
    int cmp(const FTSENT **a, const FTSENT **b);
    FTS *t = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, cmp);
    for (FTSENT *e; (e = fts_read(t));) {
        if (e->fts_info == FTS_DP) continue;
        const struct stat *s = e->fts_statp;
        char line[PATH_MAX + 128];
        int n = snprintf(line, sizeof line, "%s %o %lld %ld.%ld %ld.%ld\n", e->fts_path, s->st_mode, s->st_size,
                         s->st_mtimespec.tv_sec, s->st_mtimespec.tv_nsec, s->st_ctimespec.tv_sec, s->st_ctimespec.tv_nsec);
        CC_SHA256_Update(&c, line, (CC_LONG)n);
        if (e->fts_info != FTS_F) continue;
        int fd = open(e->fts_path, O_RDONLY);
        for (ssize_t k; (k = read(fd, buf, 1 << 20)) > 0; *bytes += (uint64_t)k) CC_SHA256_Update(&c, buf, (CC_LONG)k);
        close(fd);
        ++*files;
    }
    fts_close(t);
    CC_SHA256_Final(md, &c);
    for (int i = 0; i < 32; ++i) snprintf(hex + 2 * i, 3, "%02x", md[i]);
    free(buf);
}
int cmp(const FTSENT **a, const FTSENT **b) { return strcmp((*a)->fts_name, (*b)->fts_name); }

/* ------------------------------------------------------------- files ---- */

static void shfile(uint32_t func, const char *from, const char *to, uint32_t expect) {
    uint32_t s = isaac_guest_alloc(32u);
    memset(isaac_g(s), 0, 32u);
    isaac_w32(s + 4u, func); isaac_w32(s + 8u, S(from)); isaac_w32(s + 12u, to ? S(to) : 0); isaac_w16(s + 16u, 0x614u);
    uint32_t r = CALL(imp_shell32__SHFileOperationA, s);
    CHECK(r == expect, "SHFileOperation(%u, %s) = %u", func, from, r);
    isaac_guest_free(s);
}

static void test_files(void) {
    const char *game = getenv("ISAAC_GAME_DIR"), *save = getenv("ISAAC_SAVE_DIR"), *shop = getenv("ISAAC_WORKSHOP_DIR");
    char before[65], after[65], host[PATH_MAX], text[PATH_MAX];
    unsigned n;
    uint64_t b;
    host_put(game, "resources/Packed/Data.a", "0123456789");
    host_put(game, "resources/scripts/main.lua", "one\r\ntwo\r\n");
    host_put(game, "mods/Zeta_1/metadata.xml", "<zeta/>");
    host_put(game, "mods/Zeta_1/disable.it", "");
    host_put(game, "mods/alpha_2/metadata.xml", "<alpha/>");
    host_put(game, "mods/_under_3/metadata.xml", "<under/>");
    host_put(game, "data/alpha/save1.dat", "old save");
    host_put(game, "savedatapath.txt", "windows");
    host_put(shop, "777/metadata.xml", "<new/>");
    host_put(shop, "777/content/a.png", "png");
    host_put(game, "../outside.txt", "secret");
    snprintf(host, sizeof host, "%s/mods/link", game);
    symlink("/etc", host);
    tree_hash(game, before, &n, &b);

    /* what 0x009c8830 does to find its folders, call by call */
    CHECK((attr_("C:\\Users\\isaac/") & 0x11u) == 0x10u);
    CHECK(!mkdir_("C:\\Users\\isaac/Documents/") && last_error() == 183u);
    CHECK(!mkdir_("C:\\Users\\isaac/Documents/My Games/") && last_error() == 183u);
    CHECK(!mkdir_(SAVE) && last_error() == 183u);
    CHECK((attr_(SAVE) & 0x11u) == 0x10u);
    CHECK((attr_("C:\\isaac/mods/") & 0x11u) == 0x10u);
    /* ... then it empties <save>/mods: the player's own mods must survive it */
    host_put(save, "mods/mine/metadata.xml", "<mine/>");
    CHECK(CALL(imp_kernel32__FindFirstFileA, S(SAVE "/mods/*"), g_buf) == NONE);
    CHECK(!CALL(imp_kernel32__RemoveDirectoryA, S(SAVE "/mods/")));
    CHECK(!mkdir_(SAVE "mods"));
    CHECK(!strstr(list_a(SAVE "*"), "mods"));
    SAME(get("C:\\isaac/mods/mine/metadata.xml", "rb"), "<mine/>");
    CHECK(attr_(SAVE "/online_logs/desyncs/") == NONE);
    CHECK(mkdir_(SAVE "online_logs") && mkdir_(SAVE "online_logs/a") && mkdir_(SAVE "online_logs/b"));
    CHECK(!mkdir_(SAVE "no/such/dir") && last_error() == 3u);

    /* names: case, separators, dots; both spellings of the game folder */
    SAME(get("resources\\packed\\DATA.A", "rb"), "0123456789");
    SAME(get("./RESOURCES//packed/./data.a", "rb"), "0123456789");
    SAME(get("c:/ISAAC/resources/scripts/../packed/data.a", "rb"), "0123456789");
    CHECK(CALL(imp_api_ms_win_crt_stdio__fopen, S("resources/none.a"), S("rb")) == 0 && guest_errno() == 2u);
    CHECK(fopen_("resources", "rb") == 0 && guest_errno() == 13u);

    /* out of the folders, by any road */
    static const char *const out[] = { "../outside.txt", "..\\..\\..\\..\\etc\\passwd", "C:\\isaac\\..\\outside.txt", "/etc/passwd",
        "c:/isaac/mods/../../../etc/passwd", "mods/link/passwd", "\\\\?\\C:\\etc\\passwd", "//etc/passwd", "d:/isaac/savedatapath.txt",
        SAVE "../../../../../etc/passwd", "C:\\isaac\\resources\\..\\..\\..\\outside.txt" };
    for (unsigned i = 0; i < sizeof out / sizeof *out; ++i) {
        CHECK(!fopen_(out[i], "rb"), "%s", out[i]);
        CHECK(!fopen_(out[i], "wb"), "%s", out[i]);
        CHECK(attr_(out[i]) == NONE, "%s", out[i]);
        CHECK(remove_(out[i]) == NONE, "%s", out[i]);
    }
    CHECK(!fopen_("bad:name", "wb") && !fopen_("bad?name", "wb"));
    snprintf(host, sizeof host, "%s/mods/out", save);
    symlink(game, host);                               /* a link from the user root into the game: read, never write */
    SAME(get("mods/out/savedatapath.txt", "rb"), "windows");
    CHECK(!fopen_("mods/out/new.txt", "wb") && !fopen_("mods/out/savedatapath.txt", "ab"));
    CHECK(remove_("mods/out/savedatapath.txt") == NONE);
    shfile(3, "mods/out/mods", NULL, 5u);
    unlink(host);

    /* a write into the game folder lands in the user root and is read back */
    put("savedatapath.txt", "w", "a\nb\n");
    SAME(get("savedatapath.txt", "rb"), "a\r\nb\r\n");
    SAME(get("savedatapath.txt", "r"), "a\nb\n");
    snprintf(host, sizeof host, "%s/savedatapath.txt", save);
    CHECK(access(host, F_OK) == 0);
    put("data/alpha/save1.dat", "ab", "+more");       /* a game file changed in place: copied, then changed */
    SAME(get("data/alpha/save1.dat", "rb"), "old save+more");
    put("resources/packed/new.bin", "wb", "x");       /* below a directory only the game has */
    CHECK(!strcmp(list_a("resources/packed/*"), "./ ../ Data.a new.bin"), "%s", list_a("resources/packed/*"));

    /* text mode, pushback, positions */
    uint32_t f = fopen_("resources/scripts/main.lua", "r");
    CHECK(CALL(imp_api_ms_win_crt_stdio__fgets, g_buf, 100, f) == g_buf && !strcmp(isaac_g(g_buf), "one\n"));
    CHECK(CALL(imp_api_ms_win_crt_stdio__ftell, f) == 5u);
    CHECK(CALL(imp_api_ms_win_crt_stdio__fgetc, f) == 't' && CALL(imp_api_ms_win_crt_stdio__ungetc, 'T', f) == 'T');
    CHECK(CALL(imp_api_ms_win_crt_stdio__ftell, f) == 5u && CALL(imp_api_ms_win_crt_stdio__getc, f) == 'T');
    CHECK(fread_(g_buf, 1, 100, f) == 3u && CALL(imp_api_ms_win_crt_stdio__feof, f) == 1u);
    CALL(imp_api_ms_win_crt_stdio__clearerr, f);
    CHECK(CALL(imp_api_ms_win_crt_stdio__feof, f) == 0u && CALL(imp_api_ms_win_crt_stdio__fgetc, f) == NONE);
    CHECK(CALL(imp_api_ms_win_crt_stdio__fputc, 'x', f) == NONE && CALL(imp_api_ms_win_crt_stdio__ferror, f) == 1u);
    CHECK(CALL(imp_api_ms_win_crt_stdio__freopen, S("resources/packed/data.a"), S("rb"), f) == f);
    CHECK(fread_(g_buf, 3, 9, f) == 3u);
    fclose_(f);
    f = fopen_("x.bin", "w+b");
    CHECK(CALL(imp_api_ms_win_crt_stdio__fwrite, S("abcdef"), 1, 6, f) == 6u);
    CHECK(seek_(f, 2, 0) == 0 && CALL(imp_api_ms_win_crt_stdio__fgetc, f) == 'c');
    CHECK(seek_(f, 0, 1) == 0 && CALL(imp_api_ms_win_crt_stdio__fputc, 'D', f) == 'D');
    CHECK(seek_(f, 5000000000ll, 0) == 0 && CALL(imp_api_ms_win_crt_stdio__fputc, '!', f) == '!');
    CALL(imp_api_ms_win_crt_stdio___ftelli64, f);
    CHECK(((uint64_t)g_cpu.EDX << 32 | g_cpu.EAX) == 5000000001ull);
    CHECK(CALL(imp_api_ms_win_crt_stdio__fgetpos, f, g_buf) == 0 && isaac_r32(g_buf + 4u) == 1u);
    CHECK(seek_(f, 0, 0) == 0 && fread_(g_buf, 1, 6, f) == 6u && !memcmp(isaac_g(g_buf), "abcDef", 6));
    CHECK(seek_(f, -1, 0) == NONE);
    fclose_(f);
    CHECK(CALL(imp_kernel32__FindFirstFileA, S("x.bin"), g_buf) != NONE && isaac_r32(g_buf + 0x1cu) == 1u);
    CHECK(remove_("X.BIN") == 0 && attr_("x.bin") == NONE);
    f = fopen_("log.txt", "w");
    CHECK(isaac_fs_write_text(f, "n=42\n", 5) == 5);
    CALL(imp_api_ms_win_crt_stdio__fflush, f);
    SAME(get(SAVE "log.txt", "rb"), "n=42\r\n");      /* seen through the other name while still open */
    CHECK(remove_("log.txt") == NONE && guest_errno() == 13u);
    CHECK(!CALL(imp_kernel32__DeleteFileA, S("log.txt")) && last_error() == 32u);
    fclose_(f);

    /* a save by temporary file and rename */
    put(SAVE "options.ini", "w", "v1");
    put(SAVE "options.tmp", "w", "v2");
    CHECK(!move_(SAVE "options.tmp", SAVE "options.ini", 8u) && last_error() == 183u);
    CHECK(CALL(imp_api_ms_win_crt_filesystem__rename, S(SAVE "options.tmp"), S(SAVE "options.ini")) == NONE && guest_errno() == 17u);
    SAME(get(SAVE "options.ini", "r"), "v1");
    CHECK(move_(SAVE "options.tmp", SAVE "options.ini", 9u));
    SAME(get(SAVE "Options.ini", "r"), "v2");
    CHECK(attr_(SAVE "options.tmp") == NONE && last_error() == 2u);
    CHECK(!move_(SAVE "options.tmp", SAVE "o2", 9u) && last_error() == 2u);
    CHECK(move_(SAVE "options.ini", SAVE "OPTIONS.INI", 0u) && strstr(list_a(SAVE "*"), "OPTIONS.INI"));
    CHECK(move_(SAVE "online_logs/a", SAVE "online_logs/b/a", 8u));
    SAME(list_a(SAVE "online_logs/b/*"), "./ ../ a/");
    CHECK(!CALL(imp_kernel32__RemoveDirectoryA, S(SAVE "online_logs")) && last_error() == 145u);

    /* mods: Windows' order, both folders, and deleting what the game folder has */
    SAME(list_a("C:\\isaac/mods/*"), "./ ../ alpha_2/ mine/ Zeta_1/ _under_3/");
    SAME(list_a("C:\\isaac/mods/*eta*"), "Zeta_1/");
    CHECK(remove_("mods/zeta_1/disable.it") == 0 && attr_("mods/Zeta_1/disable.it") == NONE);
    SAME(list_a("mods/Zeta_1/*"), "./ ../ metadata.xml");
    put("mods/Zeta_1/disable.it", "wb", "");
    CHECK(attr_("mods/Zeta_1/disable.it") == 0x20u && remove_("mods/Zeta_1/disable.it") == 0);
    CHECK(attr_("mods/Zeta_1/disable.it") == NONE);
    shfile(3, "C:\\isaac/mods/alpha_2", NULL, 0);     /* the update of a Workshop mod, as 0x0090c6e7 does it */
    CHECK(attr_("mods/alpha_2") == NONE && attr_("mods/alpha_2/metadata.xml") == NONE);
    shfile(3, "C:\\isaac/mods/alpha_2", NULL, 2u);
    CHECK(mkdir_("C:\\isaac/mods/alpha_2"));
    SAME(list_a("mods/alpha_2/*"), "./ ../");
    snprintf(host, sizeof host, "%s/777", shop);
    CHECK(isaac_fs_guest_path(host, text, sizeof text) && !strcmp(text, "C:\\workshop\\777"), "%s", text);
    strlcat(text, "/*", sizeof text);
    shfile(2, text, "C:\\isaac/mods/alpha_2", 0);
    SAME(get("mods/ALPHA_2/content/a.png", "rb"), "png");
    SAME(get("mods/alpha_2/metadata.xml", "rb"), "<new/>");
    shfile(2, "mods/_under_3", "mods/copy", 0);
    SAME(get("mods/copy/metadata.xml", "rb"), "<under/>");
    CHECK(!fopen_("C:\\workshop\\777\\x", "wb") && remove_("C:\\workshop\\777\\metadata.xml") == NONE);
    CHECK(move_("mods/_under_3", "mods/moved", 0u));   /* a game folder, moved */
    SAME(list_a("mods/*"), "./ ../ alpha_2/ copy/ mine/ moved/ Zeta_1/");
    shfile(3, "C:\\isaac", NULL, 5u);
    CHECK(!CALL(imp_kernel32__RemoveDirectoryA, S("C:\\isaac")));

    /* handles: disposition, sharing, times, locks */
    uint32_t h = CALL(imp_kernel32__CreateFileA, S("resources/packed/data.a"), 0x80000000u, 1u, 0, 3u, 0x80u, 0);
    CHECK(h != NONE && CALL(imp_kernel32__GetFileTime, h, 0, 0, g_buf) == 1u);
    uint64_t ft = isaac_r32(g_buf) | (uint64_t)isaac_r32(g_buf + 4u) << 32;
    CHECK(llabs((long long)(ft / 10000000ull - 11644473600ull) - (long long)time(NULL)) < 60);
    CHECK(!fopen_("resources/packed/data.a", "r+b") && guest_errno() == 13u);
    CHECK(isaac_fs_close_handle(h) == 1 && isaac_fs_close_handle(h) == 0);
    h = CALL(imp_kernel32__CreateFileA, S("crash.dmp"), 0x40000000u, 1u, 0, 2u, 0x80u, 0);
    CHECK(h != NONE && last_error() == 0u && isaac_fs_close_handle(h));
    h = CALL(imp_kernel32__CreateFileA, S("crash.dmp"), 0x40000000u, 1u, 0, 1u, 0x80u, 0);
    CHECK(h == NONE && last_error() == 80u);
    uint32_t f1 = fopen_("crash.dmp", "ab"), f2 = fopen_("crash.dmp", "rb");
    uint32_t h1 = CALL(imp_api_ms_win_crt_stdio___get_osfhandle, CALL(imp_api_ms_win_crt_stdio___fileno, f1));
    uint32_t h2 = CALL(imp_api_ms_win_crt_stdio___get_osfhandle, CALL(imp_api_ms_win_crt_stdio___fileno, f2));
    memset(isaac_g(g_buf), 0, 20);
    CHECK((int32_t)h1 > 0 && CALL(imp_kernel32__LockFileEx, h1, 2u, 0, 1u, 0, g_buf) == 1u);
    CHECK(CALL(imp_kernel32__LockFileEx, h2, 1u, 0, 1u, 0, g_buf) == 0u && last_error() == 33u);
    CHECK(CALL(imp_kernel32__UnlockFileEx, h1, 0, 1u, 0, g_buf) == 1u);
    CHECK(CALL(imp_kernel32__LockFileEx, h2, 1u, 0, 1u, 0, g_buf) == 1u);
    fclose_(f1); fclose_(f2);

    /* the wide pair, and a name outside ASCII */
    put("mods/mine/\xe6\x97\xa5\xf0\x9f\x98\x80.txt", "wb", "");
    static const uint16_t pat[] = { 'C', ':', '\\', 'i', 's', 'a', 'a', 'c', '\\', 'm', 'o', 'd', 's', '\\', 'm', 'i', 'n', 'e', '\\', '*', 0 };
    uint32_t w = isaac_guest_alloc(sizeof pat);
    memcpy(isaac_g(w), pat, sizeof pat);
    h = CALL(imp_kernel32__FindFirstFileW, w, g_buf);
    CHECK(h != NONE && isaac_r16(g_buf + 0x2cu) == '.');
    for (int i = 0; i < 3; ++i) CHECK(CALL(imp_kernel32__FindNextFileW, h, g_buf) == 1u);
    CHECK(isaac_r16(g_buf + 0x2cu) == 0x65e5u && isaac_r16(g_buf + 0x2eu) == 0xd83du && isaac_r16(g_buf + 0x30u) == 0xde00u);
    CHECK(!CALL(imp_kernel32__FindNextFileW, h, g_buf) && last_error() == 18u && CALL(imp_kernel32__FindClose, h));

    f = CALL(imp_api_ms_win_crt_stdio__tmpfile, 0);
    CHECK(f && CALL(imp_api_ms_win_crt_stdio__fputc, 'q', f) == 'q');
    CALL(imp_api_ms_win_crt_stdio__rewind, f);
    CHECK(CALL(imp_api_ms_win_crt_stdio__fgetc, f) == 'q' && fclose_(f) == 0);
    SAME(list_a("C:\\temp\\*"), "./ ../");
    CHECK(CALL(imp_api_ms_win_crt_stdio__tmpnam, 0) && CALL(imp_api_ms_win_crt_stdio___popen, S("ls"), S("r")) == 0);
    CHECK(isaac_fs_exists_guest_path(S("resources/packed/data.a")) && !isaac_fs_exists_guest_path(S("nope")));

    tree_hash(game, after, &n, &b);
    CHECK(!strcmp(before, after), "THE GAME FOLDER CHANGED");
    printf("  made-up game folder unchanged: %u files, sha256 %.16s\n", n, after);
}

/* -------------------------------------------------- the installed game ---- */

static void test_game(void) {
    const char *home = getenv("HOME"), *set = getenv("ISAAC_GAME_DIR");
    char game[PATH_MAX], path[PATH_MAX], before[65], after[65];
    if (set && *set) strlcpy(game, set, sizeof game);
    else snprintf(game, sizeof game, "%s/Library/Application Support/Steam/steamapps/common/The Binding of Isaac Rebirth", home);
    unsigned n0, n1;
    uint64_t b0, b1;
    tree_hash(game, before, &n0, &b0);

    static const char *const archives[] = { "afterbirthp.a", "repentance.a", "sfx.a" };
    uint8_t *want = malloc(16u << 20);
    double t = emscripten_get_now();
    uint64_t total = 0;
    for (unsigned a = 0; a < 3; ++a) {
        snprintf(path, sizeof path, "%s/resources/packed/%s", game, archives[a]);
        int fd = open(path, O_RDONLY);
        struct stat st;
        fstat(fd, &st);
        snprintf(path, sizeof path, "resources\\Packed\\%s", archives[a]);
        uint32_t f = fopen_(path, "rb");
        CHECK(f && fd >= 0);
        CHECK(seek_(f, 0, 2) == 0 && CALL(imp_api_ms_win_crt_stdio__ftell, f) == (uint32_t)st.st_size);
        srandom(7);
        int bad = 0;
        for (int i = 0; i < 1500; ++i) {               /* scattered, 1 byte to 8 MiB, some past the end */
            off_t at = (off_t)(((uint64_t)random() << 20 ^ (uint64_t)random()) % (uint64_t)st.st_size);
            uint32_t len = 1u + (uint32_t)random() % (i % 100 == 0 ? 8u << 20 : i % 3 ? 2000u : 200000u);
            ssize_t k = pread(fd, want, len, at);
            bad += seek_(f, at, 0) != 0 || fread_(g_buf, 1, len, f) != (uint32_t)k || memcmp(want, isaac_g(g_buf), (size_t)k);
            total += (uint64_t)k;
        }
        CHECK(!bad, "%s: %d bad reads", archives[a], bad);
        seek_(f, 0, 0);
        bad = 0;
        for (off_t at = 0; at < 16 << 20 && at < st.st_size; at += 1024) {      /* the mount's own pattern */
            ssize_t k = pread(fd, want, 1024, at);
            bad += fread_(g_buf, 1, 1024, f) != (uint32_t)k || memcmp(want, isaac_g(g_buf), (size_t)k);
        }
        CHECK(!bad);
        fclose_(f);
        close(fd);
    }
    printf("  archives: %.0f MB in scattered reads identical, %.0f ms\n", (double)total / 1e6, emscripten_get_now() - t);
    free(want);

    /* the union, with writes aimed at the game folder */
    put("savedatapath.txt", "w", "from the port\n");
    SAME(get("savedatapath.txt", "r"), "from the port\n");
    CHECK(mkdir_("C:\\isaac/data/new mod"));
    put("C:\\isaac/data/new mod/save1.dat", "ab", "save");
    host_put(getenv("ISAAC_SAVE_DIR"), "mods/my local mod/metadata.xml", "<m/>");
    printf("  mods: %s\n", list_a("C:\\isaac/mods/*"));
    CHECK(strstr(list_a("mods/*"), "my local mod/"));
    printf("  root: %s\n", list_a("C:\\isaac/*"));
    printf("  packed: %s\n", list_a("resources/packed/*"));
    tree_hash(game, after, &n1, &b1);
    CHECK(!strcmp(before, after) && n0 == n1 && b0 == b1, "THE GAME FOLDER CHANGED");
    printf("  installed game unchanged: %u files, %.1f MB\n    before %s\n    after  %s\n", n1, (double)b1 / 1e6, before, after);
}

/* ------------------------------------------------------------- audio ---- */

void isaac_audio_pump(const CpuState *cpu);
static void *other_thread(void *u) { on_event(0x19d6, 0x19d4, NULL, 0, "", NULL); return u; }
static int g_event_calls;
static void guest_event(CpuState *restrict cpu) {
    if (isaac_arg(cpu, 0) == 0x19d6u && isaac_arg(cpu, 1) == 0x19d4u && isaac_arg(cpu, 5) == 77u) ++g_event_calls;
}
static int32_t src_i(uint32_t s, uint32_t what) {
    CALL(imp_openal32__alGetSourcei, s, what, g_buf);
    return (int32_t)isaac_r32(g_buf);
}
static uint32_t proc(uint32_t dev, const char *name) { return CALL(imp_openal32__alcGetProcAddress, dev, S(name)); }
static uint32_t callva(uint32_t fn, unsigned n, const uint32_t *a) { return isaac_guest_callv(&g_cpu, fn, 0, n, a); }

static void test_audio(void) {
    const uint32_t names = isaac_guest_alloc(64u), attrs = isaac_guest_alloc(32u);
    static const uint32_t ask[] = { 0x1991u, 0x1402u, 0x1990u, 0x1501u, 0x19acu, 0x19aeu, 0 };      /* the game's */
    memcpy(isaac_g(attrs), ask, sizeof ask);
    uint32_t dev = CALL(imp_openal32__alcOpenDevice, 0);
    uint32_t ctx = CALL(imp_openal32__alcCreateContext, dev, attrs);
    CHECK(dev && ctx && (CALL(imp_openal32__alcMakeContextCurrent, ctx) & 0xffu) == 1u);
    CALL(imp_openal32__alcProcessContext, ctx);
    const int live = isaac_mac_audio_live();
    uint32_t ext = CALL(imp_openal32__alcGetString, dev, 0x1006u);
    printf("  live %d, version %s\n  ALC extensions: %s\n", live, (char *)isaac_g(CALL(imp_openal32__alGetString, 0xB002u)),
           ext ? (char *)isaac_g(ext) : "(none)");
    static const char *const probe[] = { "ALC_SOFT_system_events", "ALC_SOFT_pause_device", "ALC_SOFT_reopen_device", "ALC_SOFT_output_mode" };
    int have = 0;
    for (unsigned i = 0; i < 4; ++i) have += (CALL(imp_openal32__alcIsExtensionPresent, dev, S(probe[i])) & 0xffu) == 1u;
    printf("  extensions the game needs: %d of 4\n", have);
    uint32_t reopen = 0, pause = 0, resume = 0;
    if (have == 4) {
        reopen = proc(dev, "alcReopenDeviceSOFT"); pause = proc(dev, "alcDevicePauseSOFT"); resume = proc(dev, "alcDeviceResumeSOFT");
        uint32_t control = proc(dev, "alcEventControlSOFT"), callback = proc(dev, "alcEventCallbackSOFT");
        CHECK(reopen && pause && resume && control && callback && !proc(dev, "alcNoSuchThing"));
        isaac_w32(g_buf, 0x19d6u);
        CHECK((callva(control, 3, (uint32_t[]){ 1, g_buf, 1 }) & 0xffu) == 1u);
        callva(callback, 2, (uint32_t[]){ isaac_native_token("guest_event", guest_event, 0), 77u });
    }

    CALL(imp_openal32__alGenSources, 1, names);
    CALL(imp_openal32__alGenBuffers, 4, names + 4u);
    const uint32_t s = isaac_r32(names);
    CHECK(s && CALL(imp_openal32__alGetError, 0) == 0);
    CALL(imp_openal32__alSourcef, s, 0x100Au, F(0.05f));
    uint32_t pcm = isaac_guest_alloc(2205u * 4u);
    for (int b = 0; b < 4; ++b) {                      /* 4 x 50 ms of 440 Hz, faded at both ends */
        for (int i = 0; i < 2205; ++i) {
            int k = b * 2205 + i, edge = k < 8820 - k ? k : 8820 - k;
            double v = sin(k * 2 * M_PI * 440 / 44100) * 8000 * (edge < 441 ? edge / 441.0 : 1);
            isaac_w32(pcm + 4u * (uint32_t)i, (uint16_t)(int16_t)v * 0x10001u);
        }
        CALL(imp_openal32__alBufferData, isaac_r32(names + 4u + 4u * (uint32_t)b), 0x1103u, pcm, 8820u, 44100u);
    }
    CALL(imp_openal32__alSourceQueueBuffers, s, 4, names + 4u);
    CHECK(CALL(imp_openal32__alGetError, 0) == 0 && src_i(s, 0x1015u) == 4 && src_i(s, 0x1010u) == 0x1011);
    double t0 = emscripten_get_now();
    CALL(imp_openal32__alSourcePlay, s);
    CHECK(src_i(s, 0x1010u) == 0x1012);
    int last = -1, steps = 0;
    double stopped = 0;
    while (emscripten_get_now() - t0 < 2000 && !stopped) {
        isaac_audio_pump(&g_cpu);
        int state = src_i(s, 0x1010u), done = src_i(s, 0x1016u);
        if (done != last) { printf("  %6.1f ms: state 0x%x, %d of 4 processed\n", emscripten_get_now() - t0, state, done); last = done; ++steps; }
        if (state == 0x1014) stopped = emscripten_get_now() - t0;
        usleep(2000);
        isaac_audio_clock_invalidate();                /* the silent model's clock moves once per frame */
    }
    CHECK(steps >= 4 && last == 4 && stopped > 150 && stopped < 700, "steps %d, stopped at %.0f ms", steps, stopped);
    CALL(imp_openal32__alSourceUnqueueBuffers, s, 4, names + 32u);
    CHECK(!memcmp(isaac_g(names + 4u), isaac_g(names + 32u), 16) && src_i(s, 0x1015u) == 0);

    /* a 120 ms frame: nothing calls in, the sound goes on */
    CALL(imp_openal32__alSourceQueueBuffers, s, 4, names + 4u);
    CALL(imp_openal32__alSourcePlay, s);
    usleep(120000);
    isaac_audio_clock_invalidate();
    int during = src_i(s, 0x1016u);
    CHECK(during >= (live ? 1 : 2) && during < 4 && src_i(s, 0x1010u) == 0x1012, "%d processed", during);
    if (live && reopen) {                              /* what the game does on a device change, in the middle of a sound */
        callva(pause, 1, &dev);
        CHECK((callva(reopen, 3, (uint32_t[]){ dev, 0, 0 }) & 0xffu) == 1u);
        callva(resume, 1, &dev);
        CHECK(src_i(s, 0x1010u) == 0x1012);
        double t1 = emscripten_get_now();
        while (src_i(s, 0x1010u) == 0x1012 && emscripten_get_now() - t1 < 1500) usleep(2000);
        CHECK(src_i(s, 0x1010u) == 0x1014 && src_i(s, 0x1016u) == 4);
        printf("  reopened mid-sound, the rest played out in %.0f ms\n", emscripten_get_now() - t1);
        g_event_calls = 0;
        pthread_t th;
        pthread_create(&th, NULL, other_thread, NULL);
        pthread_join(th, NULL);
        CHECK(g_event_calls == 0);
        isaac_audio_pump(&g_cpu);
        isaac_audio_pump(&g_cpu);
        CHECK(g_event_calls == 1, "%d", g_event_calls);
    }
    CALL(imp_openal32__alSourceStop, s);
    CALL(imp_openal32__alDeleteSources, 1, names);
    CALL(imp_openal32__alDeleteBuffers, 4, names + 4u);
    CHECK(CALL(imp_openal32__alGetError, 0) == 0);
    void isaac_audio_report(void);
    isaac_audio_report();
    CALL(imp_openal32__alcMakeContextCurrent, 0);
    CALL(imp_openal32__alcDestroyContext, ctx);
    CHECK((CALL(imp_openal32__alcCloseDevice, dev) & 0xffu) == 1u);
}

/* -------------------------------------------------------------- curl ---- */

static char g_body[1 << 16];
static uint32_t g_body_n, g_writes, g_user;
static void guest_write(CpuState *restrict cpu) {      /* size_t (char *, size_t, size_t, void *) */
    uint32_t n = isaac_arg(cpu, 1) * isaac_arg(cpu, 2);
    if (g_body_n + n < sizeof g_body) { memcpy(g_body + g_body_n, isaac_g(isaac_arg(cpu, 0)), n); g_body_n += n; }
    ++g_writes; g_user = isaac_arg(cpu, 3);
    cpu->EAX = n;
}
#define opt_(h, o, v) CALL(imp_libcurl__curl_easy_setopt, h, o, v)
static void test_curl(void) {
    uint32_t h = CALL(imp_libcurl__curl_easy_init, 0);
    CHECK(h);
    CHECK(opt_(h, 10065u, S("curl-ca-bundle.crt")) == 0);
    CHECK(opt_(h, 10002u, S("https://example.com")) == 0);
    CHECK(opt_(h, 20011u, isaac_native_token("guest_write", guest_write, 0)) == 0 && opt_(h, 10001u, 0xabcdu) == 0);
    CHECK(opt_(h, 52u, 1u) == 0 && opt_(h, 10023u, 1u) != 0 && opt_(h, 9999u, 1u) != 0);
    uint32_t r = CALL(imp_libcurl__curl_easy_perform, h);
    CHECK(r == 0 && g_writes && g_user == 0xabcdu && strstr(g_body, "Example Domain"), "curl %u, %u bytes", r, g_body_n);
    printf("  https://example.com: %u bytes in %u guest callbacks\n", g_body_n, g_writes);
    CHECK(opt_(h, 10002u, S("https://self-signed.badssl.com/")) == 0 && opt_(h, 64u, 0) == 0 && opt_(h, 81u, 0) == 0);
    r = CALL(imp_libcurl__curl_easy_perform, h);
    CHECK(r == 60u, "a bad certificate gave %u", r);
    printf("  self-signed certificate: %s\n", (char *)isaac_g(CALL(imp_libcurl__curl_easy_strerror, r)));
    CALL(imp_libcurl__curl_easy_cleanup, h);
    CHECK(CALL(imp_libcurl__curl_easy_perform, h) == 43u);

    const char *up = getenv("TEST_UPLOAD_URL");
    if (!up) return;
    put(SAVE "log.txt", "wb", "the log");             /* 0x0091ab80, call by call */
    g_body_n = 0;
    h = CALL(imp_libcurl__curl_easy_init, 0);
    uint32_t m = CALL(imp_libcurl__curl_mime_init, h), p = CALL(imp_libcurl__curl_mime_addpart, m);
    CHECK(CALL(imp_libcurl__curl_mime_name, p, S("sessionid")) == 0 && CALL(imp_libcurl__curl_mime_data, p, S("id-1"), NONE) == 0);
    p = CALL(imp_libcurl__curl_mime_addpart, m);
    CHECK(CALL(imp_libcurl__curl_mime_name, p, S("sendfiles[]")) == 0 && CALL(imp_libcurl__curl_mime_filedata, p, S(SAVE "log.txt")) == 0);
    CHECK(CALL(imp_libcurl__curl_mime_filedata, p, S("no-such.txt")) == 26u && CALL(imp_libcurl__curl_mime_filedata, p, S("/etc/passwd")) == 26u);
    CHECK(opt_(h, 10065u, S("no-such-bundle.crt")) == 0 && opt_(h, 10002u, S(up)) == 0 && opt_(h, 10269u, m) == 0);
    CHECK(opt_(h, 20011u, isaac_native_token("guest_write", guest_write, 0)) == 0);
    r = CALL(imp_libcurl__curl_easy_perform, h);
    CHECK(r == 0 && strstr(g_body, "sessionid") && strstr(g_body, "id-1") && strstr(g_body, "filename=\"log.txt\"") &&
          strstr(g_body, "the log"), "curl %u: %s", r, g_body);
    CALL(imp_libcurl__curl_mime_free, m);
    CALL(imp_libcurl__curl_easy_cleanup, h);
    printf("  form upload echoed back: %u bytes\n", g_body_n);
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (mmap((void *)ISAAC_MEM_BASE, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED ||
        mprotect(isaac_g(ISAAC_IMAGE_BASE), ISAAC_GUEST_LIMIT_VA - ISAAC_IMAGE_BASE, PROT_READ | PROT_WRITE)) { perror("mmap"); return 2; }
    if (!getenv("ISAAC_SAVE_DIR")) { puts("ISAAC_SAVE_DIR must be set: the tests write there"); return 2; }
    g_buf = isaac_guest_alloc(16u << 20);
    if (!strcmp(what, "files")) test_files();
    else if (!strcmp(what, "game")) test_game();
    else if (!strcmp(what, "audio")) test_audio();
    else if (!strcmp(what, "curl")) test_curl();
    else { puts("test_platform files|game|audio|curl"); return 2; }
    printf("%s: %d checks, %d failed\n", what, g_checks, g_bad);
    return g_bad != 0;
}
