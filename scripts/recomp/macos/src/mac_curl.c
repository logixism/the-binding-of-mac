/* mac_curl.c -- the guest's libcurl imports on macOS's own libcurl.
 *
 * v1.9.7.22 uses curl for one thing, on a thread of its own (0x0091ab80): after
 * an online desync it posts the session's log files to the developers' server.
 * It sets three options: URL, CAINFO and MIMEPOST.
 *
 * Handles are tokens. An option's type comes from the library's own table, so a
 * value is passed as the long, pointer, 64-bit offset, string or function it
 * is. A guest function is called from curl_easy_perform, on the main thread, by
 * way of a host callback. A string naming a file is translated by mac_fs.c.
 *
 * Certificates are always checked. The bundle beside the game is used when it
 * is there, macOS's trust store when it is not.
 *
 * Guest threads are slices of the main thread, so a transfer holds the frame.
 * One that the guest gave no limits stops after 10 s without a connection or
 * 15 s without data. */
#include "isaac_host.h"
#include "shim_decls.h"
#include "mac_platform.h"

#include <curl/curl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    CURL *h;
    const CpuState *cpu;                 /* while a transfer runs */
    uint32_t fn_write, fn_header, fn_read, fn_progress;
    uint32_t to_write, to_header, to_read, to_progress;
    uint32_t buf, buf_cap;               /* guest memory a callback's bytes pass through */
    uint64_t dropped;
    uint8_t limits;
} easy;

/* ------------------------------------------------------------ tokens ---- */

enum { T_FREE, T_EASY, T_MIME, T_PART };
#define TOKEN_VA  (ISAAC_HANDLE_BASE + 0x3c000u)
#define TOKEN_MAX 1024u
static struct { uint8_t kind; void *p; void *owner; } g_tok[TOKEN_MAX];

static uint32_t token(uint8_t kind, void *p, void *owner) {
    if (!p) return 0;
    for (unsigned i = 0; i < TOKEN_MAX; ++i)
        if (!g_tok[i].kind) {
            g_tok[i].kind = kind; g_tok[i].p = p; g_tok[i].owner = owner;
            return TOKEN_VA + i * 16u;
        }
    isaac_log("[isaac][curl] all %u handles are in use", TOKEN_MAX);
    return 0;
}
static void *untoken(uint8_t kind, uint32_t t) {
    uint32_t i = (t - TOKEN_VA) / 16u;
    return t >= TOKEN_VA && i < TOKEN_MAX && g_tok[i].kind == kind ? g_tok[i].p : NULL;
}
static void token_drop(const void *p) {
    for (unsigned i = 0; i < TOKEN_MAX; ++i)
        if (g_tok[i].kind && (g_tok[i].p == p || g_tok[i].owner == p)) g_tok[i].kind = T_FREE;
}

/* --------------------------------------------------------- callbacks ---- */

static uint32_t through(easy *e, size_t n) {
    if (e->buf_cap < n) {
        if (e->buf) isaac_guest_free(e->buf);
        e->buf_cap = n < CURL_MAX_WRITE_SIZE ? CURL_MAX_WRITE_SIZE : (uint32_t)n;
        if (!(e->buf = isaac_guest_alloc(e->buf_cap))) e->buf_cap = 0;
    }
    return e->buf;
}
static size_t deliver(easy *e, const char *p, size_t n, uint32_t fn, uint32_t to) {
    if (!n) return 0;
    if (!fn) {                                                   /* curl's default is fwrite to a FILE* */
        if (to) return isaac_fs_put(to, p, (uint32_t)n);
        e->dropped += n;                                         /* stdout, which a windowed game does not have */
        return n;
    }
    uint32_t va = through(e, n);
    if (!va) return 0;
    memcpy(isaac_g(va), p, n);
    const uint32_t a[4] = { va, 1u, (uint32_t)n, to };
    return isaac_guest_callv(e->cpu, fn, 0, 4, a);
}
static size_t on_write(char *p, size_t size, size_t n, void *u) {
    easy *e = u;
    return deliver(e, p, size * n, e->fn_write, e->to_write);
}
static size_t on_header(char *p, size_t size, size_t n, void *u) {
    easy *e = u;
    return e->fn_header || e->to_header ? deliver(e, p, size * n, e->fn_header, e->to_header) : size * n;
}
static size_t on_read(char *p, size_t size, size_t n, void *u) {
    easy *e = u;
    uint32_t va = e->fn_read ? through(e, size * n) : 0;
    if (!va) return CURL_READFUNC_ABORT;
    const uint32_t a[4] = { va, 1u, (uint32_t)(size * n), e->to_read };
    uint32_t got = isaac_guest_callv(e->cpu, e->fn_read, 0, 4, a);
    if (got <= size * n) memcpy(p, isaac_g(va), got);
    return got;
}
static int on_progress(void *u, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    easy *e = u;
    if (!e->fn_progress) return 0;
    const uint64_t v[4] = { (uint64_t)dt, (uint64_t)dn, (uint64_t)ut, (uint64_t)un };
    uint32_t a[9] = { e->to_progress };
    for (unsigned i = 0; i < 4; ++i) { a[1 + 2 * i] = (uint32_t)v[i]; a[2 + 2 * i] = (uint32_t)(v[i] >> 32); }
    return (int)isaac_guest_callv(e->cpu, e->fn_progress, 0, 9, a);
}

/* -------------------------------------------------------------- easy ---- */

void imp_libcurl__curl_easy_init(CpuState *restrict cpu) {
    static int ready;
    if (!ready) ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    cpu->EAX = 0;
    easy *e = calloc(1, sizeof *e);
    if (!e || !(e->h = curl_easy_init())) { free(e); return; }
    curl_easy_setopt(e->h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e->h, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(e->h, CURLOPT_WRITEDATA, e);
    curl_easy_setopt(e->h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(e->h, CURLOPT_HEADERDATA, e);
    curl_easy_setopt(e->h, CURLOPT_READFUNCTION, on_read);
    curl_easy_setopt(e->h, CURLOPT_READDATA, e);
    curl_easy_setopt(e->h, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(e->h, CURLOPT_XFERINFODATA, e);
    if (!(cpu->EAX = token(T_EASY, e, NULL))) { curl_easy_cleanup(e->h); free(e); }
}

void imp_libcurl__curl_easy_cleanup(CpuState *restrict cpu) {
    easy *e = untoken(T_EASY, isaac_arg(cpu, 0));
    if (!e) return;
    token_drop(e);
    curl_easy_cleanup(e->h);
    if (e->buf) isaac_guest_free(e->buf);
    free(e);
}

/* options whose string is the name of a file */
static int names_a_file(CURLoption o) {
    switch (o) {
    case CURLOPT_CAINFO: case CURLOPT_CAPATH: case CURLOPT_PROXY_CAINFO: case CURLOPT_PROXY_CAPATH:
    case CURLOPT_COOKIEFILE: case CURLOPT_COOKIEJAR: case CURLOPT_SSLCERT: case CURLOPT_SSLKEY:
    case CURLOPT_CRLFILE: case CURLOPT_NETRC_FILE: case CURLOPT_ISSUERCERT: return 1;
    default: return 0;
    }
}
static CURLcode set_string(easy *e, CURLoption o, uint32_t va) {
    char host[PATH_MAX];
    if (!va) return curl_easy_setopt(e->h, o, (char *)NULL);
    const uint32_t end = isaac_guest_region_end(va);
    const char *s = isaac_g(va);
    if (!end || strnlen(s, end - va) == end - va) return CURLE_BAD_FUNCTION_ARGUMENT;
    if (!names_a_file(o)) return curl_easy_setopt(e->h, o, s);              /* curl keeps a copy */
    if (!isaac_fs_host_path(s, o == CURLOPT_COOKIEJAR, host, sizeof host)) {
        if (o == CURLOPT_CAINFO || o == CURLOPT_CAPATH) {
            isaac_log("[isaac][curl] no certificate file '%s': macOS's trust store is used", s);
            return CURLE_OK;
        }
        isaac_log("[isaac][curl] option %d: no file '%s'", (int)o, s);
        return CURLE_BAD_FUNCTION_ARGUMENT;
    }
    return curl_easy_setopt(e->h, o, host);
}
static CURLcode set_function(easy *e, CURLoption o, uint32_t fn) {
    switch (o) {
    case CURLOPT_WRITEFUNCTION: e->fn_write = fn; return CURLE_OK;
    case CURLOPT_HEADERFUNCTION: e->fn_header = fn; return CURLE_OK;
    case CURLOPT_READFUNCTION: e->fn_read = fn; return CURLE_OK;
    case CURLOPT_XFERINFOFUNCTION: e->fn_progress = fn; return CURLE_OK;
    default: return CURLE_UNKNOWN_OPTION;
    }
}
static CURLcode set_data(easy *e, CURLoption o, uint32_t v) {
    switch (o) {
    case CURLOPT_WRITEDATA: e->to_write = v; return CURLE_OK;
    case CURLOPT_HEADERDATA: e->to_header = v; return CURLE_OK;
    case CURLOPT_READDATA: e->to_read = v; return CURLE_OK;
    case CURLOPT_XFERINFODATA: e->to_progress = v; return CURLE_OK;
    default: return CURLE_UNKNOWN_OPTION;
    }
}
static CURLcode set_object(easy *e, CURLoption o, uint32_t v) {
    switch (o) {
    case CURLOPT_MIMEPOST: {
        curl_mime *m = untoken(T_MIME, v);
        return m || !v ? curl_easy_setopt(e->h, o, m) : CURLE_BAD_FUNCTION_ARGUMENT;
    }
    case CURLOPT_ERRORBUFFER:                                    /* these stay in guest memory, which does not move */
        if (v && !isaac_is_guest_range(v, CURL_ERROR_SIZE)) return CURLE_BAD_FUNCTION_ARGUMENT;
        return curl_easy_setopt(e->h, o, v ? isaac_g(v) : NULL);
    case CURLOPT_POSTFIELDS: case CURLOPT_COPYPOSTFIELDS:
        if (v && !isaac_is_guest_va(v)) return CURLE_BAD_FUNCTION_ARGUMENT;
        return curl_easy_setopt(e->h, o, v ? isaac_g(v) : NULL);
    default: return CURLE_UNKNOWN_OPTION;
    }
}
static CURLcode set_long(easy *e, CURLoption o, long v) {
    if ((o == CURLOPT_SSL_VERIFYPEER || o == CURLOPT_SSL_VERIFYHOST) && v != (o == CURLOPT_SSL_VERIFYHOST ? 2 : 1)) {
        isaac_log("[isaac][curl] the game asks for unchecked certificates: they are checked");
        return CURLE_OK;
    }
    if (o == CURLOPT_CONNECTTIMEOUT || o == CURLOPT_CONNECTTIMEOUT_MS || o == CURLOPT_TIMEOUT ||
        o == CURLOPT_TIMEOUT_MS || o == CURLOPT_LOW_SPEED_TIME) e->limits = 1;
    return curl_easy_setopt(e->h, o, v);
}

void imp_libcurl__curl_easy_setopt(CpuState *restrict cpu) {
    easy *e = untoken(T_EASY, isaac_arg(cpu, 0));
    const CURLoption o = (CURLoption)isaac_arg(cpu, 1);
    const uint32_t v = isaac_arg(cpu, 2);
    if (!e) { cpu->EAX = CURLE_BAD_FUNCTION_ARGUMENT; return; }
    const struct curl_easyoption *info = curl_easy_option_by_id(o);
    CURLcode r = CURLE_UNKNOWN_OPTION;
    if (info) switch (info->type) {
    case CURLOT_LONG: case CURLOT_VALUES: r = set_long(e, o, (long)(int32_t)v); break;
    case CURLOT_OFF_T: r = curl_easy_setopt(e->h, o, (curl_off_t)(v | (uint64_t)isaac_arg(cpu, 3) << 32)); break;
    case CURLOT_STRING: r = set_string(e, o, v); break;
    case CURLOT_CBPTR: r = set_data(e, o, v); break;
    case CURLOT_FUNCTION: r = set_function(e, o, v); break;
    case CURLOT_OBJECT: r = set_object(e, o, v); break;
    default: break;                                              /* lists and blobs: the exe imports nothing that makes one */
    }
    if (r) isaac_log("[isaac][curl] curl_easy_setopt(%d %s, 0x%08x): REFUSED (%s)", (int)o,
                     info ? info->name : "unknown", v, curl_easy_strerror(r));
    cpu->EAX = (uint32_t)r;
}

void imp_libcurl__curl_easy_perform(CpuState *restrict cpu) {
    easy *e = untoken(T_EASY, isaac_arg(cpu, 0));
    if (!e || e->cpu) { cpu->EAX = CURLE_BAD_FUNCTION_ARGUMENT; return; }
    if (!e->limits) {
        curl_easy_setopt(e->h, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(e->h, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(e->h, CURLOPT_LOW_SPEED_TIME, 15L);
    }
    curl_easy_setopt(e->h, CURLOPT_NOPROGRESS, e->fn_progress ? 0L : 1L);
    e->cpu = cpu;
    e->dropped = 0;
    CURLcode r = curl_easy_perform(e->h);
    e->cpu = NULL;
    long status = 0;
    curl_easy_getinfo(e->h, CURLINFO_RESPONSE_CODE, &status);
    isaac_log("[isaac][curl] transfer: %s, HTTP %ld, %llu bytes of answer nobody asked for", curl_easy_strerror(r), status,
              (unsigned long long)e->dropped);
    cpu->EAX = (uint32_t)r;
}

void imp_libcurl__curl_easy_strerror(CpuState *restrict cpu) {
    static uint32_t va;
    if (!va && !(va = isaac_guest_alloc(256u))) { cpu->EAX = 0; return; }
    strlcpy(isaac_g(va), curl_easy_strerror((CURLcode)isaac_arg(cpu, 0)), 256u);
    cpu->EAX = va;
}

/* -------------------------------------------------------------- mime ---- */

void imp_libcurl__curl_mime_init(CpuState *restrict cpu) {
    easy *e = untoken(T_EASY, isaac_arg(cpu, 0));
    curl_mime *m = e ? curl_mime_init(e->h) : NULL;
    cpu->EAX = token(T_MIME, m, NULL);
    if (m && !cpu->EAX) curl_mime_free(m);
}
void imp_libcurl__curl_mime_free(CpuState *restrict cpu) {
    curl_mime *m = untoken(T_MIME, isaac_arg(cpu, 0));
    if (!m) return;
    token_drop(m);                                               /* and its parts */
    curl_mime_free(m);
}
void imp_libcurl__curl_mime_addpart(CpuState *restrict cpu) {
    curl_mime *m = untoken(T_MIME, isaac_arg(cpu, 0));
    cpu->EAX = m ? token(T_PART, curl_mime_addpart(m), m) : 0;
}
void imp_libcurl__curl_mime_name(CpuState *restrict cpu) {
    curl_mimepart *p = untoken(T_PART, isaac_arg(cpu, 0));
    char name[1024];
    const char *s = isaac_guest_cstr(isaac_arg(cpu, 1), name, sizeof name, "curl_mime_name");
    cpu->EAX = p && s ? (uint32_t)curl_mime_name(p, s) : CURLE_BAD_FUNCTION_ARGUMENT;
}
void imp_libcurl__curl_mime_data(CpuState *restrict cpu) {
    curl_mimepart *p = untoken(T_PART, isaac_arg(cpu, 0));
    const uint32_t va = isaac_arg(cpu, 1), size = isaac_arg(cpu, 2), end = va ? isaac_guest_region_end(va) : 0;
    cpu->EAX = CURLE_BAD_FUNCTION_ARGUMENT;
    if (!p || !end) return;
    const size_t n = size == UINT32_MAX ? strnlen(isaac_g(va), end - va) : size;     /* CURL_ZERO_TERMINATED */
    if (n < end - va) cpu->EAX = (uint32_t)curl_mime_data(p, isaac_g(va), n);        /* curl keeps a copy */
}
void imp_libcurl__curl_mime_filedata(CpuState *restrict cpu) {
    curl_mimepart *p = untoken(T_PART, isaac_arg(cpu, 0));
    char name[1024], host[PATH_MAX];
    const char *s = isaac_guest_cstr(isaac_arg(cpu, 1), name, sizeof name, "curl_mime_filedata");
    cpu->EAX = CURLE_BAD_FUNCTION_ARGUMENT;
    if (!p || !s) return;
    if (!isaac_fs_host_path(s, 0, host, sizeof host)) {
        isaac_log("[isaac][curl] curl_mime_filedata: no file '%s'", s);
        cpu->EAX = CURLE_READ_ERROR;
        return;
    }
    cpu->EAX = (uint32_t)curl_mime_filedata(p, host);
}
