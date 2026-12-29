/* mac_crt.c -- CRT and C++ runtime imports the web build never needed: what
 * the lifted Lua DLL uses, what game v1.9.7.22 added, and __stdio_common_
 * vsscanf, whose upstream version hands guest pointers to the host's sscanf. */
#include "isaac_host.h"
#include "shim_decls.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mac_printf.h"

double emscripten_get_now(void);
/* mac_fs.c: the characters written, -1 on failure, -2 when it is a console stream */
int isaac_fs_write_text(uint32_t stream, const char *text, uint32_t n);
/* mac_math.c: the UCRT's own digits and spellings */
int isaac_x86_strtod(const char *s, unsigned width, double *out);

/* Sizes as the UCRT has them: `long` and pointers are 4 bytes, `ll`, `I64` and
 * `j` are 8. */
enum { SZ_CHAR = 1, SZ_SHORT = 2, SZ_INT = 4, SZ_LONGLONG = 8 };

static void ret_d(CpuState *cpu, double v) { memcpy(cpu->ST0, &v, 8); memset(cpu->ST0 + 8, 0, 2); }

/* ------------------------------------------------------------ printf ---- */

/* (options:64, buffer, count, format, locale, va_list) */
#define OPTIONS(cpu) (isaac_arg(cpu, 0) | (uint64_t)isaac_arg(cpu, 1) << 32)

void imp_api_ms_win_crt_stdio____stdio_common_vsprintf(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)isaac_guest_vsprintf(OPTIONS(cpu), isaac_arg(cpu, 2), isaac_arg(cpu, 3), isaac_arg(cpu, 4),
                                              isaac_arg(cpu, 6), isaac_retaddr(cpu));
}
void imp_api_ms_win_crt_stdio____stdio_common_vsprintf_s(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)isaac_guest_vsprintf_s(OPTIONS(cpu), isaac_arg(cpu, 2), isaac_arg(cpu, 3), isaac_arg(cpu, 4),
                                                isaac_arg(cpu, 6), isaac_retaddr(cpu));
}
/* ... with a character limit after the buffer size */
void imp_api_ms_win_crt_stdio____stdio_common_vsnprintf_s(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)isaac_guest_vsnprintf_s(OPTIONS(cpu), isaac_arg(cpu, 2), isaac_arg(cpu, 3), isaac_arg(cpu, 4),
                                                 isaac_arg(cpu, 5), isaac_arg(cpu, 7), isaac_retaddr(cpu));
}
/* (options:64, stream, format, locale, va_list) */
void imp_api_ms_win_crt_stdio____stdio_common_vfprintf(CpuState *restrict cpu) {
    const uint32_t stream = isaac_arg(cpu, 2), fmt = isaac_arg(cpu, 3), ap = isaac_arg(cpu, 5), from = isaac_retaddr(cpu);
    const int n = isaac_x86_vsnprintf(NULL, 0, OPTIONS(cpu), fmt, ap, from);
    if (n < 0) { cpu->EAX = (uint32_t)-1; return; }
    char *text = malloc((size_t)n + 1u);
    isaac_x86_vsnprintf(text, (size_t)n + 1u, OPTIONS(cpu), fmt, ap, from);
    const int filed = isaac_fs_write_text(stream, text, (uint32_t)n);
    if (filed == -2) isaac_log("[isaac][guest-log] %.*s", n && text[n - 1] == '\n' ? n - 1 : n, text);
    free(text);
    cpu->EAX = filed == -1 ? (uint32_t)-1 : (uint32_t)n;
}

/* ------------------------------------------------------------ sscanf ---- */

/* An integer that does not fit wraps, as in the UCRT. */
static void store_int(uint32_t va, unsigned size, uint64_t v) {
    if (isaac_is_guest_range(va, size)) memcpy(isaac_g(va), &v, size);
}

static const char *scan_int(const char *s, unsigned width, int base, uint64_t *out) {
    const char *p = s, *end = s + strnlen(s, width);
    int neg = 0, digits = 0;
    uint64_t v = 0;
    if (p < end && (*p == '+' || *p == '-')) neg = *p++ == '-';
    if ((base == 0 || base == 16) && end - p >= 2 && p[0] == '0' && (p[1] | 32) == 'x') {
        const int hex = end - p >= 3 && isxdigit((unsigned char)p[2]);
        if (hex) { p += 2; base = 16; }
    }
    if (base == 0) base = p < end && *p == '0' ? 8 : 10;
    for (; p < end; ++p, ++digits) {
        const int c = (unsigned char)*p;
        const int d = isdigit(c) ? c - '0' : isalpha(c) ? (c | 32) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * (unsigned)base + (unsigned)d;
    }
    if (!digits) return NULL;
    *out = neg ? 0u - v : v;
    return p;
}

static int guest_sscanf(const char *s, size_t len, const char *f, uint32_t ap) {
    const char *const start = s;
    int assigned = 0;
    (void)len;
    for (; *f; ++f) {
        if (isspace((unsigned char)*f)) { while (isspace((unsigned char)*s)) ++s; continue; }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') { ++f; while (isspace((unsigned char)*s)) ++s; }
            if (*s != *f) return !*s && !assigned ? -1 : assigned;
            ++s;
            continue;
        }
        ++f;
        const int skip = *f == '*';
        if (skip) ++f;
        unsigned width = 0;
        while (isdigit((unsigned char)*f)) width = width * 10u + (unsigned)(*f++ - '0');
        unsigned size = SZ_INT;
        if (*f == 'h') { size = SZ_SHORT; if (*++f == 'h') { size = SZ_CHAR; ++f; } }
        else if (*f == 'l') { if (*++f == 'l') { size = SZ_LONGLONG; ++f; } else size = 0; }
        else if (*f == 'j' || *f == 'L') { size = SZ_LONGLONG; ++f; }
        else if (*f == 'z' || *f == 't') ++f;
        else if (!strncmp(f, "I64", 3)) { size = SZ_LONGLONG; f += 3; }
        else if (!strncmp(f, "I32", 3)) f += 3;
        const char conv = *f;
        const uint32_t dst = skip || conv == 0 ? 0 : isaac_r32(ap);
        if (!skip && conv) ap += 4u;
        if (conv != 'c' && conv != '[' && conv != 'n') while (isspace((unsigned char)*s)) ++s;
        if (conv == 'n') {
            if (!skip) store_int(dst, size ? size : SZ_INT, (uint64_t)(s - start));
            continue;
        }
        if (!*s) return assigned ? assigned : -1;
        switch (conv) {
        case 'd': case 'u': case 'i': case 'x': case 'X': case 'o': case 'p': {
            const int base = conv == 'i' ? 0 : conv == 'o' ? 8 : conv == 'd' || conv == 'u' ? 10 : 16;
            uint64_t v = 0;
            const char *e = scan_int(s, width ? width : 256u, base, &v);
            if (!e) return assigned;
            s = e;
            if (!skip) { store_int(dst, size ? size : SZ_INT, v); ++assigned; }
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double d = 0;
            const int n = isaac_x86_strtod(s, width, &d);
            if (n <= 0) return assigned;
            s += n;
            if (!skip) {
                if (size == 0 || size == SZ_LONGLONG) {            /* %lf, %Lf: both are double */
                    if (isaac_is_guest_range(dst, 8)) memcpy(isaac_g(dst), &d, 8);
                } else {
                    const float v = (float)d;
                    if (isaac_is_guest_range(dst, 4)) memcpy(isaac_g(dst), &v, 4);
                }
                ++assigned;
            }
            break;
        }
        case 's': case 'c': case '[': {
            uint8_t in[256];
            unsigned max = width ? width : conv == 'c' ? 1u : 0xffffffffu, n = 0;
            if (conv == '[') {
                const int neg = f[1] == '^';
                f += neg ? 2 : 1;
                memset(in, neg, sizeof in);
                const char *first = f;
                for (; *f && (*f != ']' || f == first); ++f) {
                    unsigned lo = (uint8_t)*f, hi = lo;
                    if (f[1] == '-' && f[2] && f[2] != ']') { hi = (uint8_t)f[2]; f += 2; }
                    for (unsigned c = lo; c <= hi; ++c) in[c] = !neg;
                }
                in[0] = 0;
            } else {
                for (unsigned c = 0; c < 256; ++c) in[c] = c && (conv == 'c' || !isspace((int)c));
            }
            while (n < max && in[(uint8_t)s[n]]) ++n;
            if (!n || (conv == 'c' && n < max)) return assigned;
            if (!skip) {
                const uint32_t total = n + (conv != 'c');
                if (isaac_is_guest_range(dst, total)) {
                    memcpy(isaac_g(dst), s, n);
                    if (conv != 'c') *(uint8_t *)isaac_g(dst + n) = 0;
                }
                ++assigned;
            }
            s += n;
            break;
        }
        default:
            isaac_log("[isaac][crt] sscanf: unsupported conversion '%%%c'", conv ? conv : '?');
            return assigned;
        }
    }
    return assigned;
}

void imp_api_ms_win_crt_stdio____stdio_common_vsscanf(CpuState *restrict cpu) {
    /* (options:64, buffer, buffer_count, format, locale, va_list) */
    const uint32_t buf = isaac_arg(cpu, 2), count = isaac_arg(cpu, 3), fmt = isaac_arg(cpu, 4);
    const uint32_t end = isaac_guest_region_end(buf);
    if (!end || !isaac_is_guest_va(fmt)) { cpu->EAX = (uint32_t)-1; return; }
    const uint32_t cap = count < end - buf ? count : end - buf;
    const char *s = (const char *)isaac_g(buf);
    const size_t len = strnlen(s, cap);
    char *copy = NULL;
    if (len == cap) {                                  /* a counted buffer without a terminator */
        copy = malloc(len + 1);
        memcpy(copy, s, len);
        copy[len] = 0;
        s = copy;
    }
    cpu->EAX = (uint32_t)guest_sscanf(s, len, (const char *)isaac_g(fmt), isaac_arg(cpu, 6));
    free(copy);
}

/* ------------------------------------------------------ ctype, string ---- */

#define CTYPE(name) \
    void imp_api_ms_win_crt_string__##name(CpuState *restrict cpu) { \
        const uint32_t c = isaac_arg(cpu, 0); \
        cpu->EAX = c < 128u && name((int)c) ? 1u : 0u; \
    }
CTYPE(isxdigit)
CTYPE(islower)
CTYPE(iscntrl)
CTYPE(isalpha)
CTYPE(isalnum)
CTYPE(isupper)
CTYPE(isgraph)

void imp_api_ms_win_crt_string__towupper(CpuState *restrict cpu) {
    const uint32_t c = isaac_arg(cpu, 0) & 0xffffu;
    cpu->EAX = c >= 'a' && c <= 'z' ? c - 32u : c;     /* the "C" locale */
}
void imp_api_ms_win_crt_string__strcoll(CpuState *restrict cpu) {
    const int r = strcmp((const char *)isaac_g(isaac_arg(cpu, 0)), (const char *)isaac_g(isaac_arg(cpu, 1)));
    cpu->EAX = (uint32_t)(r < 0 ? -1 : r > 0);
}
void imp_vcruntime140__strrchr(CpuState *restrict cpu) {
    const uint32_t s = isaac_arg(cpu, 0);
    const char *base = (const char *)isaac_g(s), *r = strrchr(base, (int)(isaac_arg(cpu, 1) & 0xffu));
    cpu->EAX = r ? s + (uint32_t)(r - base) : 0u;
}

/* ------------------------------------------------------------ locale ---- */

/* Only "C" exists: asking for it (or for nothing) succeeds, any other fails. */
static uint32_t guest_text(const char *s) {
    const uint32_t n = (uint32_t)strlen(s) + 1u, va = isaac_guest_alloc(n);
    memcpy(isaac_g(va), s, n);
    return va;
}
void imp_api_ms_win_crt_locale__setlocale(CpuState *restrict cpu) {
    static uint32_t c_name;
    const uint32_t want = isaac_arg(cpu, 1);
    const char *s = want ? (const char *)isaac_g(want) : "";
    if (!c_name) c_name = guest_text("C");
    cpu->EAX = !*s || !strcmp(s, "C") ? c_name : 0u;
}
void imp_api_ms_win_crt_locale__localeconv(CpuState *restrict cpu) {
    static uint32_t conv;
    if (!conv) {
        /* struct lconv: 10 narrow strings, 8 chars, 8 wide strings */
        const uint32_t point = guest_text("."), none = guest_text("");
        conv = isaac_guest_alloc(80u);
        memset(isaac_g(conv), 0, 80);
        for (unsigned i = 0; i < 10; ++i) isaac_w32(conv + 4u * i, i ? none : point);
        memset(isaac_g(conv + 40u), 0x7f, 8);
    }
    cpu->EAX = conv;
}

/* -------------------------------------------------------------- time ---- */

void imp_api_ms_win_crt_time__clock(CpuState *restrict cpu) {
    cpu->EAX = (uint32_t)emscripten_get_now();         /* wall time since the start, in ms, as the UCRT */
}
void imp_api_ms_win_crt_time___difftime64(CpuState *restrict cpu) {
    const int64_t a = (int64_t)(isaac_arg(cpu, 0) | (uint64_t)isaac_arg(cpu, 1) << 32);
    const int64_t b = (int64_t)(isaac_arg(cpu, 2) | (uint64_t)isaac_arg(cpu, 3) << 32);
    ret_d(cpu, (double)(a - b));
}
void imp_api_ms_win_crt_time___mktime64(CpuState *restrict cpu) {
    const uint32_t p = isaac_arg(cpu, 0);
    if (!isaac_is_guest_range(p, 36u)) { isaac_ret64(cpu, ~0ull); return; }
    int32_t v[9];
    memcpy(v, isaac_g(p), sizeof v);
    struct tm tm = { .tm_sec = v[0], .tm_min = v[1], .tm_hour = v[2], .tm_mday = v[3], .tm_mon = v[4],
                     .tm_year = v[5], .tm_isdst = v[8] };
    const time_t t = mktime(&tm);
    if (t != (time_t)-1) {
        const int32_t w[9] = { tm.tm_sec, tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon,
                               tm.tm_year, tm.tm_wday, tm.tm_yday, tm.tm_isdst };
        memcpy(isaac_g(p), w, sizeof w);
    }
    isaac_ret64(cpu, (uint64_t)t);
}

/* ----------------------------------------------------------- process ---- */

void imp_api_ms_win_crt_runtime__system(CpuState *restrict cpu) {
    /* system(NULL) asks whether there is a shell; mods get neither */
    if (isaac_arg(cpu, 0)) isaac_log("[isaac][crt] system() refused");
    cpu->EAX = isaac_arg(cpu, 0) ? (uint32_t)-1 : 0u;
}
void imp_api_ms_win_crt_runtime___execute_onexit_table(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_api_ms_win_crt_runtime___seh_filter_dll(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_vcruntime140____std_type_info_destroy_list(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_kernel32__DisableThreadLibraryCalls(CpuState *restrict cpu) { cpu->EAX = 1; }
void imp_kernel32__LoadLibraryExA(CpuState *restrict cpu) { cpu->EAX = 0; }   /* Lua's C-module loader: none here */
void imp_kernel32__SetThreadExecutionState(CpuState *restrict cpu) { cpu->EAX = 0x80000000u; }
void imp_winmm__timeBeginPeriod(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_winmm__timeEndPeriod(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_winmm__timeGetDevCaps(CpuState *restrict cpu) {
    if (isaac_is_guest_range(isaac_arg(cpu, 0), 8u)) {
        isaac_w32(isaac_arg(cpu, 0), 1u);
        isaac_w32(isaac_arg(cpu, 0) + 4u, 1000000u);
    }
    cpu->EAX = 0;
}
void imp_ole32__CoInitialize(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_ole32__CoUninitialize(CpuState *restrict cpu) { (void)cpu; }

/* ------------------------------------------------------ std:: runtime ---- */

/* Guest code runs on one thread, so a lock is always free. */
void imp_msvcp140___Mtx_init_in_situ(CpuState *restrict cpu) {
    if (isaac_is_guest_range(isaac_arg(cpu, 0), 48u)) memset(isaac_g(isaac_arg(cpu, 0)), 0, 48);
    cpu->EAX = 0;
}
void imp_msvcp140___Mtx_destroy_in_situ(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_msvcp140___Mtx_lock(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_msvcp140___Mtx_unlock(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_msvcp140____Throw_C_error_std__YAXH_Z(CpuState *restrict cpu) {
    isaac_log("[isaac][msvcp] std::_Throw_C_error(%u)", isaac_arg(cpu, 0));
    isaac_shutdown("a standard library lock failed");
}

/* codecvt<char, char, mbstate_t>, which std::filebuf looks up: characters pass
 * through unconverted, and a filebuf that is told so never calls in or out. */
static void facet_one(CpuState *restrict cpu) { cpu->EAX = 1; }
static void facet_zero(CpuState *restrict cpu) { cpu->EAX = 0; }
void imp_msvcp140____Getcat___codecvt_DDU_Mbstatet___std__SAIPAPBVfacet_locale_2_PBV42__Z(CpuState *restrict cpu) {
    static uint32_t facet;
    const uint32_t out = isaac_arg(cpu, 0);
    if (!facet) {
        const uint32_t vt = isaac_guest_alloc(48u);
        facet = isaac_guest_alloc(8u);
        isaac_w32(vt, isaac_native_token("codecvt::destroy", facet_zero, 4));
        isaac_w32(vt + 4u, isaac_native_token("codecvt::_Incref", facet_zero, 0));
        isaac_w32(vt + 8u, isaac_native_token("codecvt::_Decref", facet_zero, 0));
        for (unsigned i = 3; i < 12; ++i)              /* do_always_noconv, do_max_length, do_encoding */
            isaac_w32(vt + 4u * i, isaac_native_token("codecvt::one", facet_one, 0));
        isaac_w32(facet, vt);
        isaac_w32(facet + 4u, 0x7fffffffu);
    }
    if (isaac_is_guest_range(out, 4u) && !isaac_r32(out)) isaac_w32(out, facet);
    cpu->EAX = 2;                                      /* LC_CTYPE's category index */
}
void imp_vcruntime140____current_exception(CpuState *restrict cpu) {
    static uint32_t cell;
    if (!cell) { cell = isaac_guest_alloc(4u); isaac_w32(cell, 0); }
    cpu->EAX = cell;
}
void imp_vcruntime140____current_exception_context(CpuState *restrict cpu) {
    imp_vcruntime140____current_exception(cpu);
}
