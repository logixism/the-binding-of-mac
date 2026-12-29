/* mac_printf.c -- the UCRT's printf engine over guest memory.
 *
 * Text the game formats ends up in state other players compare against (seeds,
 * Lua numbers turned into strings and back), so the output follows ucrtbase:
 * its spelling of infinities and NaN, 13-digit %a, 8-digit upper-case %p,
 * 32-bit `long`, and the rounding each caller asks for. The exe passes
 * STANDARD_ROUNDING (exact halves go to even); Lua5.3.3r.dll does not, and
 * there an exact half goes away from zero. */
#include "isaac_host.h"
#include "mac_printf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xlocale.h>

enum { F_MINUS = 1, F_PLUS = 2, F_SPACE = 4, F_ALT = 8, F_ZERO = 16 };

/* ------------------------------------------------------------- output ---- */

/* Counts everything, keeps what fits. */
typedef struct { char *buf; size_t cap, len; } sink;

static void put(sink *k, const char *s, size_t n) {
    if (k->len < k->cap) memcpy(k->buf + k->len, s, n < k->cap - k->len ? n : k->cap - k->len);
    k->len += n;
}
static void fill(sink *k, char c, size_t n) {
    if (k->len < k->cap) memset(k->buf + k->len, c, n < k->cap - k->len ? n : k->cap - k->len);
    k->len += n;
}
/* [pad] prefix [zeros] body [pad] */
static void field(sink *k, unsigned fl, int width, const char *pre, size_t npre, const char *s, size_t n) {
    const size_t used = npre + n, pad = width > 0 && (size_t)width > used ? (size_t)width - used : 0;
    if (!(fl & (F_MINUS | F_ZERO))) fill(k, ' ', pad);
    put(k, pre, npre);
    if ((fl & (F_MINUS | F_ZERO)) == F_ZERO) fill(k, '0', pad);
    put(k, s, n);
    if (fl & F_MINUS) fill(k, ' ', pad);
}

/* ------------------------------------------------------------- floats ---- */

static double from_bits(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static uint64_t to_bits(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }

/* Is |v| exactly halfway between two decimals with `places` fraction digits
 * (negative: tens, hundreds, ...)? A double with f fraction bits has exactly f
 * decimals and the last is a 5, so for places >= 0 the answer is f == places+1. */
static int exact_half(double v, int places) {
    const uint64_t b = to_bits(v);
    int e = (int)(b >> 52 & 0x7ff);
    uint64_t m = b & 0xfffffffffffffull;
    if (e) m |= 0x10000000000000ull; else e = 1;
    if (!m) return 0;
    const int frac = 1075 - e - __builtin_ctzll(m);
    if (places >= 0) return frac == places + 1;
    if (frac > 0) return 0;
    char t[400];
    const int n = snprintf_l(t, sizeof t, NULL, "%.0f", v);
    if (n < -places || t[n + places] != '5') return 0;
    for (int i = n + places + 1; i < n; ++i) if (t[i] != '0') return 0;
    return 1;
}
static int exponent10(double v) {                       /* of a value %.*e does not round */
    char t[64];
    snprintf_l(t, sizeof t, NULL, "%.40e", v);
    return v == 0 ? 0 : atoi(strchr(t, 'e') + 1);
}

/* v is an exact half at the last digit %f or %e would print: write it one digit
 * longer, which is exact and ends in 5, drop the 5 and add one to the rest. */
static size_t half_up(char *t, size_t cap, char conv, int prec, int alt, double v) {
    const int lower = conv | 32;
    char tail[8] = "";
    if (lower == 'g') {
        /* the exponent after rounding picks the style, as in half_up's %e */
        size_t n = half_up(t, cap, conv == 'G' ? 'E' : 'e', prec - 1, 1, v);
        const char *e = strpbrk(t, "eE");
        const int x = atoi(e + 1);
        if (x < -4 || x >= prec) snprintf(tail, sizeof tail, "%s", e);
        else {
            /* the half sits prec - 1 - (exponent before rounding) places down */
            const int places = prec - 1 - exponent10(v);
            half_up(t, cap, 'f', places, 1, v);
            n = strlen(t);
            if (x != exponent10(v)) { t[--n] = 0; }     /* 9.95 -> 10.0: one digit fewer */
        }
        if (*tail) *strpbrk(t, "eE") = 0;
        n = strlen(t);
        if (!alt) {
            while (n && t[n - 1] == '0') --n;
            if (n && t[n - 1] == '.') --n;
        }
        strcpy(t + n, tail);
        return n + strlen(tail);
    }
    const char spec[] = { '%', '.', '*', conv, 0 };
    snprintf_l(t, cap, NULL, spec, prec + 1, v);
    char *e = lower == 'e' ? strpbrk(t, "eE") : t + strlen(t);
    snprintf(tail, sizeof tail, "%s", e);
    *--e = 0;                                           /* the 5 */
    if (!prec && !alt) *--e = 0;                        /* and the point */
    char *p = e;
    while (p > t) {
        --p;
        if (*p == '.') continue;
        if (*p != '9') { ++*p; break; }
        *p = '0';
        if (p == t) {                                   /* 9.9 -> 10.0 */
            if (lower == 'f') { memmove(t + 1, t, (size_t)(e - t) + 1); *t = '1'; ++e; }
            else { *t = '1'; snprintf(tail, sizeof tail, "%c%+03d", conv, atoi(tail + 1) + 1); }
        }
    }
    strcpy(e, tail);
    return (size_t)(e - t) + strlen(tail);
}

/* %a: the UCRT prints a subnormal as 0x0.…p-1022 and all 13 digits */
static size_t hex_float(char *t, double v, int prec, unsigned fl, int upper, unsigned options) {
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    const uint64_t b = to_bits(v);
    int e = (int)(b >> 52 & 0x7ff);
    uint64_t m = b & 0xfffffffffffffull;
    if (e) { m |= 0x10000000000000ull; e -= 1023; } else e = m ? -1022 : 0;
    if (prec < 0) prec = 13;
    if (prec < 13) {
        const int drop = 4 * (13 - prec);
        const uint64_t half = 1ull << (drop - 1), rem = m & ((half << 1) - 1);
        m >>= drop;
        if (rem > half || (rem == half && (!(options & ISAAC_PRINTF_STANDARD_ROUNDING) || (m & 1)))) ++m;
        m <<= drop;
    }
    char *p = t;
    *p++ = dig[m >> 52];
    if (prec > 0 || (fl & F_ALT)) *p++ = '.';
    for (int i = 0; i < prec; ++i) *p++ = i < 13 ? dig[m >> (48 - 4 * i) & 15] : '0';
    p += snprintf(p, 8, "%c%+d", upper ? 'P' : 'p', e);
    return (size_t)(p - t);
}

static void fmt_double(sink *k, unsigned fl, int width, int prec, char conv, double v, unsigned options) {
    const int upper = conv < 'a', lower = conv | 32;
    const uint64_t b = to_bits(v), a = b & 0x7fffffffffffffffull;
    char pre[4];
    size_t npre = 0;
    if (b >> 63) pre[npre++] = '-';
    else if (fl & F_PLUS) pre[npre++] = '+';
    else if (fl & F_SPACE) pre[npre++] = ' ';

    if (a >= 0x7ff0000000000000ull) {
        const char *s = a == 0x7ff0000000000000ull ? (upper ? "INF" : "inf")
            : !(a & 0x8000000000000ull) ? (upper ? "NAN(SNAN)" : "nan(snan)")
            : b == 0xfff8000000000000ull ? (upper ? "NAN(IND)" : "nan(ind)") : (upper ? "NAN" : "nan");
        field(k, fl & ~(unsigned)F_ZERO, width, pre, npre, s, strlen(s));
        return;
    }
    v = from_bits(a);
    const size_t need = (size_t)(prec < 0 ? 13 : prec) + 340u;
    char small[1024], *t = need <= sizeof small ? small : malloc(need);
    size_t n;
    if (!t) return;
    if (lower == 'a') {
        pre[npre++] = '0';
        pre[npre++] = upper ? 'X' : 'x';
        n = hex_float(t, v, prec, fl, upper, options);
    } else {
        if (prec < 0) prec = 6;
        if (lower == 'g' && !prec) prec = 1;
        const int places = lower == 'f' ? prec : prec - (lower == 'g') - exponent10(v);
        if (!(options & ISAAC_PRINTF_STANDARD_ROUNDING) && exact_half(v, places))
            n = half_up(t, need, conv, prec, (fl & F_ALT) != 0, v);
        else {
            const char spec[] = { '%', (fl & F_ALT) ? '#' : '.', (fl & F_ALT) ? '.' : '*', (fl & F_ALT) ? '*' : conv,
                                  (fl & F_ALT) ? conv : 0, 0 };
            n = (size_t)snprintf_l(t, need, NULL, spec, prec, v);
        }
    }
    field(k, fl, width, pre, npre, t, n);
    if (t != small) free(t);
}

int isaac_x86_fmt_double(char *out, size_t cap, const char *spec, int width, int prec, unsigned options, double v) {
    unsigned fl = 0;
    if (*spec == '%') ++spec;
    for (;; ++spec) {
        if (*spec == '-') fl |= F_MINUS;
        else if (*spec == '+') fl |= F_PLUS;
        else if (*spec == ' ') fl |= F_SPACE;
        else if (*spec == '#') fl |= F_ALT;
        else if (*spec == '0') fl |= F_ZERO;
        else break;
    }
    if (width < 0) { fl |= F_MINUS; width = -width; }
    sink k = { out, cap ? cap - 1 : 0, 0 };
    fmt_double(&k, fl, width, prec, *spec, v, options);
    if (cap) out[k.len < cap ? k.len : cap - 1] = 0;
    return (int)k.len;
}

/* ------------------------------------------------------------- engine ---- */

static uint32_t next32(uint32_t *ap) {
    const uint32_t v = isaac_is_guest_range(*ap, 4u) ? isaac_r32(*ap) : 0u;
    *ap += 4u;
    return v;
}
static uint64_t next64(uint32_t *ap) {
    const uint64_t lo = next32(ap);
    return lo | (uint64_t)next32(ap) << 32;
}

static void fmt_int(sink *k, unsigned fl, int width, int prec, char conv, uint64_t v, unsigned size) {
    const int is_signed = conv == 'd' || conv == 'i';
    char pre[4], t[32];
    size_t npre = 0, n = sizeof t;
    const char *dig = conv == 'X' || conv == 'p' ? "0123456789ABCDEF" : "0123456789abcdef";
    if (size < 8) {
        const unsigned sh = 64u - 8u * size;
        v = is_signed ? (uint64_t)((int64_t)(v << sh) >> sh) : v << sh >> sh;
    }
    if (is_signed) {
        if ((int64_t)v < 0) { pre[npre++] = '-'; v = 0u - v; }
        else if (fl & F_PLUS) pre[npre++] = '+';
        else if (fl & F_SPACE) pre[npre++] = ' ';
    }
    const unsigned base = conv == 'o' ? 8 : is_signed || conv == 'u' ? 10 : 16;
    if (conv == 'p') { prec = 8; fl &= ~(unsigned)F_ALT; }
    if ((fl & F_ALT) && base == 16 && v) { pre[npre++] = '0'; pre[npre++] = conv; }
    const int zero = !v;
    for (; v; v /= base) t[--n] = dig[v % base];
    if (zero && (prec < 0 || (base == 8 && (fl & F_ALT)))) t[--n] = '0';
    if ((fl & F_ALT) && base == 8 && !zero) t[--n] = '0';
    const size_t have = sizeof t - n;
    if (prec >= 0) fl &= ~(unsigned)F_ZERO;
    if (prec >= 0 && (size_t)prec > have) {
        const size_t lead = (size_t)prec - have, all = npre + (size_t)prec;
        const size_t pad = width > 0 && (size_t)width > all ? (size_t)width - all : 0;
        if (!(fl & F_MINUS)) fill(k, ' ', pad);
        put(k, pre, npre);
        fill(k, '0', lead);
        put(k, t + n, have);
        if (fl & F_MINUS) fill(k, ' ', pad);
        return;
    }
    field(k, fl, width, pre, npre, t + n, have);
}

/* A guest string, at most prec characters, narrowed when wide: the "C" locale
 * holds one byte per character and cannot represent the rest. */
static int fmt_str(sink *k, unsigned fl, int width, int prec, uint32_t va, int wide) {
    const size_t max = prec < 0 ? (size_t)-1 : (size_t)prec;
    const uint32_t end = va ? isaac_guest_region_end(va) : 0;
    if (!va || !end) {
        if (va) isaac_log("[isaac][crt] printf: string pointer 0x%08x is not guest memory", va);
        field(k, fl, width, "", 0, "(null)", max < 6 ? max : 6);
        return 1;
    }
    const size_t room = (end - va) >> wide, lim = max < room ? max : room;
    if (!wide) {
        const char *s = (const char *)isaac_g(va);
        field(k, fl, width, "", 0, s, strnlen(s, lim));
        return 1;
    }
    size_t n = 0;
    while (n < lim && isaac_r16(va + 2u * (uint32_t)n)) ++n;
    char *t = malloc(n + 1);
    if (!t) return 0;
    int ok = 1;
    for (size_t i = 0; i < n; ++i) {
        const uint16_t c = isaac_r16(va + 2u * (uint32_t)i);
        ok &= c < 256;
        t[i] = (char)c;
    }
    if (ok) field(k, fl, width, "", 0, t, n);
    free(t);
    return ok;
}

/* -> characters produced, or -1 on an error the UCRT reports as such */
static int run(sink *k, unsigned options, const char *f, uint32_t ap, uint32_t caller) {
    while (*f) {
        const char *q = strchr(f, '%');
        if (!q) { put(k, f, strlen(f)); break; }
        put(k, f, (size_t)(q - f));
        f = q + 1;
        unsigned fl = 0;
        for (;; ++f) {
            if (*f == '-') fl |= F_MINUS;
            else if (*f == '+') fl |= F_PLUS;
            else if (*f == ' ') fl |= F_SPACE;
            else if (*f == '#') fl |= F_ALT;
            else if (*f == '0') fl |= F_ZERO;
            else break;
        }
        int width = 0, prec = -1;
        if (*f == '*') {
            width = (int)next32(&ap);
            if (width < 0) { fl |= F_MINUS; width = -width; }
            ++f;
        } else while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            prec = 0;
            if (*++f == '*') { prec = (int)next32(&ap); if (prec < 0) prec = -1; ++f; }
            else while (*f >= '0' && *f <= '9') prec = prec * 10 + (*f++ - '0');
        }
        unsigned size = 4;
        int wide = 0, narrow = 0;
        if (*f == 'h') { size = 2; narrow = 1; if (*++f == 'h') { size = 1; ++f; } }
        else if (*f == 'l') { if (*++f == 'l') { size = 8; ++f; } else wide = 1; }
        else if (*f == 'w') { wide = 1; ++f; }
        else if (*f == 'j') { size = 8; ++f; }
        else if (*f == 'z' || *f == 't' || *f == 'L') ++f;
        else if (*f == 'I') {
            ++f;
            if (f[0] == '6' && f[1] == '4') { size = 8; f += 2; }
            else if (f[0] == '3' && f[1] == '2') f += 2;
        }
        const char conv = *f;
        if (!conv) break;
        ++f;
        switch (conv) {
        case 'd': case 'i': case 'u': case 'o': case 'x': case 'X':
            fmt_int(k, fl, width, prec, conv, size == 8 ? next64(&ap) : next32(&ap), size);
            break;
        case 'p':
            fmt_int(k, fl, width, prec, conv, next32(&ap), 4);
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            fmt_double(k, fl, width, prec, conv, from_bits(next64(&ap)), options);
            break;
        case 'c': case 'C': {
            const uint32_t c = next32(&ap);
            const char ch = (char)c;
            if ((wide || (conv == 'C' && !narrow)) && (c & 0xffffu) > 255u) return -1;
            field(k, fl, width, "", 0, &ch, 1);
            break;
        }
        case 's': case 'S':
            if (!fmt_str(k, fl, width, prec, next32(&ap), wide || (conv == 'S' && !narrow))) return -1;
            break;
        case 'n':                       /* off by default in the UCRT: an invalid parameter */
            isaac_log("[isaac][crt] printf: %%n refused (caller 0x%08x)", caller);
            return -1;
        default:                        /* '%' and unknown letters print themselves */
            put(k, &conv, 1);
            break;
        }
    }
    return k->len > 0x7fffffffu ? -1 : (int)k->len;
}

int isaac_x86_vsnprintf(char *out, size_t cap, uint64_t options, uint32_t fmt, uint32_t ap, uint32_t caller) {
    sink k = { out, cap ? cap - 1 : 0, 0 };
    const int r = isaac_is_guest_va(fmt) ? run(&k, (unsigned)options, (const char *)isaac_g(fmt), ap, caller) : -1;
    if (cap) out[k.len < cap ? k.len : cap - 1] = 0;
    return r;
}

/* Clip a guest buffer to the memory that is really there. */
static size_t guest_cap(uint32_t buf, uint32_t n) {
    const uint32_t end = isaac_guest_region_end(buf);
    return end <= buf ? 0 : n < end - buf ? n : end - buf;
}

/* __stdio_common_vsprintf: _vsnprintf, snprintf and plain vsprintf differ only
 * in what happens when the text does not fit. */
int isaac_guest_vsprintf(uint64_t options, uint32_t buf, uint32_t n, uint32_t fmt, uint32_t ap, uint32_t caller) {
    const char *f = isaac_is_guest_va(fmt) ? (const char *)isaac_g(fmt) : NULL;
    const size_t cap = buf ? guest_cap(buf, n) : 0;
    char *b = cap ? (char *)isaac_g(buf) : NULL;
    if (!f) return -1;
    sink k = { b, cap, 0 };
    const int r = run(&k, (unsigned)options, f, ap, caller);
    if (!buf) return r;
    if (options & ISAAC_PRINTF_LEGACY_VSNPRINTF) {     /* no room, no terminator */
        if (r >= 0 && (size_t)r < cap) b[r] = 0;
        return r < 0 || (size_t)r > cap || !cap ? -1 : r;
    }
    if (cap) b[r >= 0 && (size_t)r < cap ? (size_t)r : r < 0 && k.len < cap ? k.len : cap - 1] = 0;
    if (r < 0 || (options & ISAAC_PRINTF_STANDARD_SNPRINTF)) return r;
    return !cap ? -1 : (size_t)r < cap ? r : -2;
}

int isaac_guest_vsprintf_s(uint64_t options, uint32_t buf, uint32_t n, uint32_t fmt, uint32_t ap, uint32_t caller) {
    const size_t cap = buf ? guest_cap(buf, n) : 0;
    if (!cap || !isaac_is_guest_va(fmt)) return -1;
    char *b = (char *)isaac_g(buf);
    sink k = { b, cap, 0 };
    const int r = run(&k, (unsigned)options, (const char *)isaac_g(fmt), ap, caller);
    if (r >= 0 && (size_t)r < cap) { b[r] = 0; return r; }
    /* The UCRT calls the invalid parameter handler, which ends the process. */
    b[0] = 0;
    isaac_log("[isaac][crt] vsprintf_s: %d characters do not fit in %u (caller 0x%08x)", r, n, caller);
    isaac_w32(ISAAC_TEB_VA + 0x800u, 34u);
    return -1;
}

int isaac_guest_vsnprintf_s(uint64_t options, uint32_t buf, uint32_t n, uint32_t count, uint32_t fmt, uint32_t ap,
                            uint32_t caller) {
    const size_t cap = buf ? guest_cap(buf, n) : 0;
    if (!cap || !isaac_is_guest_va(fmt)) return -1;
    char *b = (char *)isaac_g(buf);
    const size_t keep = count == 0xffffffffu || count >= cap ? cap - 1 : count;
    sink k = { b, keep, 0 };
    const int r = run(&k, (unsigned)options, (const char *)isaac_g(fmt), ap, caller);
    b[k.len < keep ? k.len : keep] = 0;
    if (r >= 0 && (size_t)r <= keep) return r;
    if (r >= 0 && count != 0xffffffffu && count >= cap) {   /* did not fit and was not asked to truncate */
        b[0] = 0;
        isaac_log("[isaac][crt] vsnprintf_s: %d characters do not fit in %u (caller 0x%08x)", r, n, caller);
        isaac_w32(ISAAC_TEB_VA + 0x800u, 34u);
    }
    return -1;
}
