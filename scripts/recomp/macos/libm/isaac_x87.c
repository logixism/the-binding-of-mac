/* x87 transcendental instructions and RCPSS, modelled in software.
 *
 * ucrtbase's 32-bit math still issues FPATAN for atan2 and FSIN/FCOS/FPTAN for
 * sin/cos/tan of arguments at or above 90112. An x87 result has a 64-bit
 * significand and is then stored as a double, so it is rounded twice; the
 * helpers below compute to about 2^-100 relative and perform both roundings.
 * Intel specifies these instructions to within one unit of the 64th bit, so a
 * CPU may differ from the model only when that last unit decides the rounding
 * to 53 bits (about one result in 2000). */
#include "isaac_libm.h"

#include <string.h>

#pragma STDC FP_CONTRACT OFF

typedef unsigned __int128 u128;
typedef __int128 i128;
typedef struct { double h, l; } dd;

static inline uint64_t bits(double d) { uint64_t b; memcpy(&b, &d, 8); return b; }
static inline double dbl(uint64_t b) { double d; memcpy(&d, &b, 8); return d; }
static inline double pow2(int e) { return dbl((uint64_t)(e + 1023) << 52); }

static inline dd two_sum(double a, double b) {
    double s = a + b, t = s - a;
    return (dd){s, (a - (s - t)) + (b - t)};
}
static inline dd quick(double a, double b) { double s = a + b; return (dd){s, b - (s - a)}; }
static inline dd dd_add(dd a, dd b) {
    dd s = two_sum(a.h, b.h), t = two_sum(a.l, b.l);
    s = quick(s.h, s.l + t.h);
    return quick(s.h, s.l + t.l);
}
static inline dd dd_mul(dd a, dd b) {
    double p = a.h * b.h, e = __builtin_fma(a.h, b.h, -p);
    return quick(p, e + (a.h * b.l + a.l * b.h));
}
static inline dd dd_div(dd a, dd b) {
    double q = a.h / b.h;
    dd r = dd_add(a, dd_mul((dd){-q, 0}, b));
    double q2 = r.h / b.h;
    r = dd_add(r, dd_mul((dd){-q2, 0}, b));
    dd s = quick(q, q2);
    return quick(s.h, s.l + r.h / b.h);
}

/* round v (normal, not tiny) to 64 significant bits, scale by 2^k, store as a
 * double: the FSTP m64 at the end of every x87 path */
static double store80(dd v, int k) {
    uint64_t b = bits(v.h), sign = b & 0x8000000000000000ull;
    int e = (int)((b >> 52) & 0x7ff) - 1023;
    if (sign) v.l = -v.l;
    uint64_t m = (b & 0xfffffffffffffull) | 0x10000000000000ull;
    if (m == 0x10000000000000ull && v.l < 0) { m = 0x20000000000000ull; --e; }
    /* one unit of the 64th bit is 2^(e-63); m has 11 bits to spare */
    uint64_t f = (m << 11) + (uint64_t)(int64_t)__builtin_rint(v.l * pow2(63 - e));
    if (!f) { f = 0x8000000000000000ull; ++e; }   /* 2^64 less nothing */
    e += k;
    int drop = 11;
    if (e < -1022) drop += -1022 - e;
    if (drop > 64) return dbl(sign);
    uint64_t q = drop == 64 ? 0 : f >> drop, half = 1ull << (drop - 1);
    uint64_t rem = drop == 64 ? f : f & ((half << 1) - 1);
    if (rem > half || (rem == half && (q & 1))) ++q;
    if (e < -1022) return dbl(sign | q);          /* carries into the exponent */
    if (q >> 53) { q >>= 1; ++e; }
    if (e > 1023) return dbl(sign | 0x7ff0000000000000ull);
    return dbl(sign | (uint64_t)(e + 1023) << 52 | (q & 0xfffffffffffffull));
}

double isaac_x87_scale(double lo, double hi, double p2) {
    double p = lo * hi, e = __builtin_fma(lo, hi, -p);
    if (p == 0) return hi * p2;
    /* FMUL at 64 bits */
    double u = pow2((int)((bits(p) >> 52) & 0x7ff) - 1023 - 63);
    if (!(bits(p) & 0xfffffffffffffull) && (e < 0) != (p < 0) && e != 0) u *= 0.5;
    e = __builtin_rint(e / u) * u;
    dd s = quick(hi, p);
    return store80((dd){s.h, s.l + e}, (int)((bits(p2) >> 52) & 0x7ff) - 1023);
}

/* ---- FPATAN ------------------------------------------------------------ */

/* atan(i/64) */
static const double ATAN_TAB[65][2] = {
    {0x0.0p+0, 0x0.0p+0},
    {0x1.fff555bbb729bp-7, -0x1.220c39d4dff50p-61},
    {0x1.ffd55bba97625p-6, -0x1.5ec431444912cp-60},
    {0x1.7fb818430da2ap-5, -0x1.86ef8f794f105p-63},
    {0x1.ff55bb72cfdeap-5, -0x1.c934d86d23f1dp-60},
    {0x1.3f59f0e7c559dp-4, 0x1.ac4ce285df847p-58},
    {0x1.7ee182602f10fp-4, -0x1.cfb654c0c3d98p-58},
    {0x1.be39ebe6f07c3p-4, 0x1.f7b8f29a05987p-58},
    {0x1.fd5ba9aac2f6ep-4, -0x1.cd37686760c17p-59},
    {0x1.1e1fafb043727p-3, -0x1.b485914dacf8cp-59},
    {0x1.3d6eee8c6626cp-3, 0x1.61a3b0ce9281bp-57},
    {0x1.5c9811e3ec26ap-3, -0x1.054ab2c010f3dp-58},
    {0x1.7b97b4bce5b02p-3, 0x1.347b0b4f881cap-58},
    {0x1.9a6a8e96c8626p-3, 0x1.cf601e7b4348ep-59},
    {0x1.b90d7529260a2p-3, 0x1.17b10d2e0e5abp-61},
    {0x1.d77d5df205736p-3, 0x1.c648d1534597ep-57},
    {0x1.f5b75f92c80ddp-3, 0x1.8ab6e3cf7afbdp-57},
    {0x1.09dc597d86362p-2, 0x1.62e47390cb865p-56},
    {0x1.18bf5a30bf178p-2, 0x1.30ca4748b1bf9p-57},
    {0x1.278372057ef46p-2, -0x1.077cdd36dfc81p-56},
    {0x1.362773707ebccp-2, -0x1.963a544b672d8p-57},
    {0x1.44aa436c2af0ap-2, -0x1.5d5e43c55b3bap-56},
    {0x1.530ad9951cd4ap-2, -0x1.2566480884082p-57},
    {0x1.614840309cfe2p-2, -0x1.a725715711f00p-56},
    {0x1.6f61941e4def1p-2, -0x1.c63aae6f6e918p-56},
    {0x1.7d5604b63b3f7p-2, 0x1.69c885c2b249ap-56},
    {0x1.8b24d394a1b25p-2, 0x1.b6d0ba3748fa8p-56},
    {0x1.98cd5454d6b18p-2, 0x1.9e6c988fd0a77p-56},
    {0x1.a64eec3cc23fdp-2, -0x1.24dec1b50b7ffp-56},
    {0x1.b3a911da65c6cp-2, 0x1.ae187b1ca5040p-56},
    {0x1.c0db4c94ec9f0p-2, -0x1.cc1ce70934c34p-56},
    {0x1.cde53432c1351p-2, -0x1.a2cfa4418f1adp-56},
    {0x1.dac670561bb4fp-2, 0x1.a2b7f222f65e2p-56},
    {0x1.e77eb7f175a34p-2, 0x1.0e53dc1bf3435p-56},
    {0x1.f40dd0b541418p-2, -0x1.a3992dc382a23p-57},
    {0x1.0039c73c1a40cp-1, -0x1.b32c949c9d593p-55},
    {0x1.0657e94db30d0p-1, -0x1.d5b495f6349e6p-56},
    {0x1.0c6145b5b43dap-1, 0x1.974fa13b5404fp-58},
    {0x1.1255d9bfbd2a9p-1, -0x1.2bdaee1c0ee35p-58},
    {0x1.1835a88be7c13p-1, 0x1.c621cec00c301p-55},
    {0x1.1e00babdefeb4p-1, -0x1.928df287a668fp-58},
    {0x1.23b71e2cc9e6ap-1, 0x1.c421c9f38224ep-57},
    {0x1.2958e59308e31p-1, -0x1.09e73b0c6c087p-56},
    {0x1.2ee628406cbcap-1, 0x1.c5d5e9ff0cf8dp-55},
    {0x1.345f01cce37bbp-1, 0x1.1021137c71102p-55},
    {0x1.39c391cd4171ap-1, -0x1.2304331d8bf46p-55},
    {0x1.3f13fb89e96f4p-1, 0x1.ecf8b492644f0p-56},
    {0x1.445065b795b56p-1, -0x1.f76d0163f79c8p-56},
    {0x1.4978fa3269ee1p-1, 0x1.2419a87f2a458p-56},
    {0x1.4e8de5bb6ec04p-1, 0x1.4a33dbeb3796cp-55},
    {0x1.538f57b89061fp-1, -0x1.1bb74abda520cp-55},
    {0x1.587d81f732fbbp-1, -0x1.5e5c9d8c5a950p-56},
    {0x1.5d58987169b18p-1, 0x1.0028e4bc5e7cap-57},
    {0x1.6220d115d7b8ep-1, -0x1.2b785350ee8c1p-57},
    {0x1.66d663923e087p-1, -0x1.6ea6febe8bbbap-56},
    {0x1.6b798920b3d99p-1, -0x1.a80386188c50ep-55},
    {0x1.700a7c5784634p-1, -0x1.8c34d25aadef6p-56},
    {0x1.748978fba8e0fp-1, 0x1.7b2a6165884a1p-59},
    {0x1.78f6bbd5d315ep-1, 0x1.406a089803740p-55},
    {0x1.7d528289fa093p-1, 0x1.560821e2f3aa9p-55},
    {0x1.819d0b7158a4dp-1, -0x1.bf76229d3b917p-56},
    {0x1.85d69576cc2c5p-1, 0x1.6b66e7fc8b8c3p-57},
    {0x1.89ff5ff57f1f8p-1, -0x1.55b9a5e177a1bp-55},
    {0x1.8e17aa99cc05ep-1, -0x1.ec182ab042f61p-56},
    {0x1.921fb54442d18p-1, 0x1.1a62633145c07p-55},
};

static const dd PI = {0x1.921fb54442d18p+1, 0x1.1a62633145c07p-53};
static const dd PI_2 = {0x1.921fb54442d18p+0, 0x1.1a62633145c07p-54};

double isaac_x87_atan2(double y, double x) {
    uint64_t by = bits(y), bx = bits(x), sy = by & 0x8000000000000000ull;
    int neg = (int)(bx >> 63);
    uint64_t ay = by ^ sy, ax = bx & 0x7fffffffffffffffull;
    if (ay > 0x7ff0000000000000ull || ax > 0x7ff0000000000000ull) {
        /* the larger significand wins on the x87; quiet it */
        uint64_t my = ay > 0x7ff0000000000000ull ? ay & 0x7ffffffffffffull : 0;
        uint64_t mx = ax > 0x7ff0000000000000ull ? ax & 0x7ffffffffffffull : 0;
        int isy = ay > 0x7ff0000000000000ull, isx = ax > 0x7ff0000000000000ull;
        int pick_y = isy && (!isx || my > mx || (my == mx && !sy));
        return dbl((pick_y ? by : bx) | 0x8000000000000ull);
    }
    if (ay == 0) return dbl(sy | (neg ? 0x400921fb54442d18ull : 0));
    if (ax == 0) return dbl(sy | 0x3ff921fb54442d18ull);
    if (ax == 0x7ff0000000000000ull) {
        if (ay == ax) return dbl(sy | (neg ? 0x4002d97c7f3321d2ull : 0x3fe921fb54442d18ull));
        return dbl(sy | (neg ? 0x400921fb54442d18ull : 0));
    }
    if (ay == 0x7ff0000000000000ull) return dbl(sy | 0x3ff921fb54442d18ull);

    /* bring both into [1,2) and keep the exponent difference */
    int ey = (int)(ay >> 52), ex = (int)(ax >> 52);
    if (!ey) { int s = __builtin_clzll(ay) - 11; ay <<= s; ey = 1 - s; }
    if (!ex) { int s = __builtin_clzll(ax) - 11; ax <<= s; ex = 1 - s; }
    double fy = dbl((ay & 0xfffffffffffffull) | 0x3ff0000000000000ull);
    double fx = dbl((ax & 0xfffffffffffffull) | 0x3ff0000000000000ull);
    int k = ey - ex;                              /* y/x = fy/fx * 2^k */
    dd r;
    if (k < -70) {                                /* atan(t) = t to 2^-140 */
        r = dd_div((dd){fy, 0}, (dd){fx, 0});
        if (!neg) return dbl(sy | bits(store80(r, k)));
        /* pi minus less than 2^-69: the last of the 64 bits is unaffected */
        return dbl(sy | 0x400921fb54442d18ull);
    }
    if (k > 70) return dbl(sy | 0x3ff921fb54442d18ull);
    int swap = k > 0 || (k == 0 && fy > fx);      /* atan(y/x) = pi/2 - atan(x/y) */
    double n = swap ? fx : fy, d = swap ? fy : fx;
    n *= pow2(swap ? -k : k);                     /* n <= d, d in [1,2) */
    int i = (int)(n / d * 64.0 + 0.5);
    if (i == 0) r = dd_div((dd){n, 0}, (dd){d, 0});
    else {
        double c = i * 0x1p-6, cd = c * d, cn = c * n;
        dd nu = two_sum(n, -cd), de = two_sum(d, cn);
        nu = quick(nu.h, nu.l - __builtin_fma(c, d, -cd));
        de = quick(de.h, de.l + __builtin_fma(c, n, -cn));
        r = dd_div(nu, de);
    }
    dd z = dd_mul(r, r);                          /* |r| <= 2^-7 */
    double t = z.h;
    double q = t * (0x1.999999999999ap-3 - t * (0x1.2492492492492p-3 -
               t * (0x1.c71c71c71c71cp-4 - t * (0x1.745d1745d1746p-4 -
               t * (0x1.3b13b13b13b14p-4 - t * 0x1.1111111111111p-4)))));
    dd s = dd_add((dd){-0x1.5555555555555p-2, -0x1.5555555555555p-56}, (dd){q, 0});
    s = dd_mul(dd_mul(s, z), r);
    r = dd_add(r, s);
    if (i) r = dd_add((dd){ATAN_TAB[i][0], ATAN_TAB[i][1]}, r);
    if (swap) r = dd_add(PI_2, neg ? r : (dd){-r.h, -r.l});
    else if (neg) r = dd_add(PI, (dd){-r.h, -r.l});
    return dbl(sy | bits(store80(r, 0)));
}

/* ---- FSIN / FCOS / FPTAN for |x| >= 90112 ------------------------------- */

/* Intel reduces with a 66-bit pi; AMD's is longer, so the two disagree here. */
#define PI66 (((u128)3 << 64) | 0x243f6a8885a308d3ull)

/* quadrant and remainder of |x| by pi/2; FPREM1 by the 64-bit pi first when x
 * is outside the instructions' range, as ucrtbase does */
static dd reduce(double ax, unsigned *quad) {
    uint64_t b = bits(ax);
    int e = (int)(b >> 52) - 1075;
    u128 v = (b & 0xfffffffffffffull) | 0x10000000000000ull;
    int neg = 0;
    if (e > 10) {                                 /* x >= 2^63 */
        const uint64_t pi64 = 0xc90fdaa22168c235ull;   /* * 2^-62 */
        u128 r = v % pi64;
        for (int s = e + 62; s > 0; ) {
            int n = s > 60 ? 60 : s;
            r = (r << n) % pi64;
            s -= n;
        }
        if (r * 2 > pi64) { r = pi64 - r; neg = 1; }   /* FPREM1: nearest */
        v = r << 3;                               /* units of 2^-65 */
    } else {
        v <<= e + 65;
    }
    u128 q = v / PI66;
    i128 r = (i128)(v - q * PI66);
    if ((u128)r * 2 > PI66) { r -= (i128)PI66; ++q; }
    if (neg) { r = -r; q = 0u - q; }
    *quad = (unsigned)q & 3u;
    double h = (double)r;
    return (dd){h * 0x1p-65, (double)(r - (i128)h) * 0x1p-65};
}

/* sum of (-z)^n / (2n+odd)! from n = 1, |z| <= (pi/4)^2 */
static dd taylor(dd z, int odd) {
    dd s = {0, 0}, mz = {-z.h, -z.l};
    for (int n = 15; n >= 1; --n) {
        double f = (double)(2 * n + odd) * (double)(2 * n + odd - 1);
        s = dd_div(dd_mul(dd_add((dd){1, 0}, s), mz), (dd){f, 0});
    }
    return s;
}
static dd sin_k(dd r) { return dd_add(r, dd_mul(r, taylor(dd_mul(r, r), 1))); }
static dd cos_k(dd r) { return dd_add((dd){1, 0}, taylor(dd_mul(r, r), 0)); }
static double signed80(dd v, int neg) {
    if (v.h == 0) return neg ? -0.0 : 0.0;
    double d = store80(v, 0);
    return neg ? -d : d;
}

double isaac_x87_sin(double x) {
    unsigned q;
    dd r = reduce(__builtin_fabs(x), &q);
    return signed80(q & 1 ? cos_k(r) : sin_k(r), (x < 0) ^ (q >> 1));
}
double isaac_x87_cos(double x) {
    unsigned q;
    dd r = reduce(__builtin_fabs(x), &q);
    return signed80(q & 1 ? sin_k(r) : cos_k(r), ((q + 1) >> 1) & 1);
}
double isaac_x87_tan(double x) {
    unsigned q;
    dd r = reduce(__builtin_fabs(x), &q), s = sin_k(r), c = cos_k(r);
    return signed80(q & 1 ? dd_div(c, s) : dd_div(s, c), (x < 0) ^ (q & 1));
}

/* ---- FPREM ------------------------------------------------------------- */

double isaac_fmod(double x, double y) {
    uint64_t bx = bits(x), by = bits(y), s = bx & 0x8000000000000000ull;
    uint64_t a = bx ^ s, b = by & 0x7fffffffffffffffull;
    if (a >= 0x7ff0000000000000ull || b > 0x7ff0000000000000ull || b == 0) {
        int nx = a > 0x7ff0000000000000ull, ny = b > 0x7ff0000000000000ull;
        if (!nx && !ny) return dbl(0xfff8000000000000ull);
        uint64_t mx = nx ? a & 0x7ffffffffffffull : 0, my = ny ? b & 0x7ffffffffffffull : 0;
        int pick_x = nx && (!ny || mx > my || (mx == my && !s));
        return dbl((pick_x ? bx : by) | 0x8000000000000ull);
    }
    if (a < b) return x;
    int ea = (int)(a >> 52), eb = (int)(b >> 52);
    uint64_t ma = a & 0xfffffffffffffull, mb = b & 0xfffffffffffffull;
    if (ea) ma |= 0x10000000000000ull; else ea = 1;
    if (eb) mb |= 0x10000000000000ull; else eb = 1;
    ma %= mb;
    for (int n = ea - eb; n > 0 && ma; ) {
        int k = n > 11 ? 11 : n;
        ma = (ma << k) % mb;
        n -= k;
    }
    if (!ma) return dbl(s);
    int sh = __builtin_clzll(ma) - 11;
    if (sh >= eb) sh = eb - 1;
    ma <<= sh;
    eb -= sh;
    return dbl(s | (ma >> 52 ? ma + ((uint64_t)(eb - 1) << 52) : ma));
}

/* ---- RCPSS -------------------------------------------------------------- */

/* Intel's table is 2/m at the midpoint of each of 2048 intervals of the
 * significand m in [1,2), rounded to 12 fraction bits; checked equal on all
 * 2048 entries. AMD uses other values: there log and pow can pick the
 * neighbouring table entry and end one unit in the last place apart. */
uint32_t isaac_intel_rcpss(uint32_t b) {
    uint32_t i = (b >> 12) & 0x7ffu;
    uint32_t n = ((1u << 26) / (4096u + 2u * i + 1u) + 1u) >> 1;
    return ((253u - (b >> 23)) << 23) + ((n - 4096u) << 11);
}
