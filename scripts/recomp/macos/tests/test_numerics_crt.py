"""Do the CRT's math, printf, strtod and strtol give ucrtbase.dll's results?

Always: recorded ucrtbase outputs (GOLDEN). With a genuine x86 ucrtbase.dll at
$ISAAC_UCRT_DLL (default .scratch/num/ucrt/ucrtbase_19041.dll) and numpy: random
differential runs, and the table of last-bit mismatches per libm function.

  python scripts/recomp/macos/tests/test_numerics_crt.py [samples per range]
"""
import ctypes
import glob
import os
import random
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MAC = os.path.dirname(HERE)
REPO = os.path.abspath(os.path.join(MAC, "..", "..", ".."))
OUT = os.path.join(REPO, ".scratch", "num", "test")
DLL = os.environ.get("ISAAC_UCRT_DLL", os.path.join(REPO, ".scratch", "num", "ucrt", "ucrtbase_19041.dll"))
STD, LEGACY = 0x24, 0x04          # the exe's options word, and Lua's


def D(*v):
    return struct.pack("<%dd" % len(v), *v)


def Q(*v):
    return struct.pack("<%dQ" % len(v), *v)


def I(*v):
    return struct.pack("<%dI" % len(v), *[x & 0xffffffff for x in v])


NANS = Q(0x7ff << 52, 0xfff << 52, 0x7ff8 << 48, 0xfff8 << 48, 0x7ff0000000000001, 0xfff8000000000001)
GOLDEN_FMT = [
    ("%.0f|%.0f|%.0f|%.0f", D(.5, 1.5, 2.5, -.5), "0|2|2|-0", "1|2|3|-1"),
    ("%.2f|%.1f|%.1f", D(2.675, .25, .35), "2.67|0.2|0.3", "2.67|0.3|0.3"),
    ("%.2g|%.0e|%.0g", D(.125, 2.5, 2.5), "0.12|2e+00|2", "0.13|3e+00|3"),
    ("%.14g|%.17g|%g", D(.1, .1, 999999.5), "0.1|0.10000000000000001|1e+06", None),
    ("%f|%f|%f|%f|%f|%f", NANS, "inf|-inf|nan|-nan(ind)|nan(snan)|-nan", None),
    ("%F|%G|%E|%.2A", Q(*[0xfff8 << 48] * 4), "-NAN(IND)|-NAN(IND)|-NAN(IND)|-NAN(IND)", None),
    ("%010f|%-6f|%+f|%05f", NANS[:8] * 3 + Q(0xfff8 << 48), "       inf|inf   |+inf|-nan(ind)", None),
    ("%a|%A|%.3a|%a|%.1a", D(1., 3.14159, 3.14159, 5e-324, 1.15625),
     "0x1.0000000000000p+0|0X1.921F9F01B866EP+1|0x1.922p+1|0x0.0000000000001p-1022|0x1.2p+0",
     "0x1.0000000000000p+0|0X1.921F9F01B866EP+1|0x1.922p+1|0x0.0000000000001p-1022|0x1.3p+0"),
    ("%#.0f|%#g|%#.0e|%020a", D(3., 3., 3., 1.), "3.|3.00000|3.e+00|0x1.0000000000000p+0", None),
    ("%+08.3f|%-10.2f|% 5.1f|", D(3.14159, 2.5, 1.), "+003.142|2.50      |  1.0|", None),
    ("%d|%5d|%-5d|%05d|%+d|% d", I(5, 42, 42, 42, 42, 42), "5|   42|42   |00042|+42| 42", None),
    ("%.3d|%08.3d|%.0d|%.0d", I(7, 7, 0, 1), "007|     007||1", None),
    ("%#x|%#X|%#o|%#x|%#.3x|%#010x", I(255, 255, 8, 0, 1, 1), "0xff|0XFF|010|0|0x001|0x00000001", None),
    ("%u|%i|%hd|%hhd|%hu|%hhu", I(-1, -1, 70000, 300, 70000, 300), "4294967295|-1|4464|44|4464|44", None),
    ("%lld|%I64u|%llx|%ld|%lu", I(-5, -1, -5, -1, -5, -1, 5, -1), "-5|18446744073709551611|fffffffffffffffb|5|4294967295", None),
    ("%p|%#p|%10p|", I(0x1234abcd, 2, 3), "1234ABCD|00000002|  00000003|", None),
    ("%*d|%-*d|%.*d|%*d|", I(5, 1, -5, 1, -1, 3, -6, 42), "    1|1    |3|42    |", None),
    ("%c|%5c|%05c|%5%|%k|", I(65, 67, 65), "A|    C|0000A|%|k|", None),
    ("%#o|%#.0o|%.0x|%#.2o", I(0, 0, 0, 8), "0|0||010", None),
]
GOLDEN_STRTOD = [
    (b"1.5", 3, 0x3ff8 << 48), (b" \t\n1e5x", 6, 0x40f86a0000000000), (b"0x1.8p3", 7, 0x4028 << 48), (b"0x", 1, 0),
    (b"0x.8", 4, 0x3fe0 << 48), (b"0xg", 1, 0), (b"infin", 3, 0x7ff << 52), (b"INFINITY", 8, 0x7ff << 52),
    (b"nan", 3, 0x7fffffffffffffff), (b"nan(ind)", 8, 0xfff8 << 48), (b"-nan(snan)", 10, 0xfff0000000000001),
    (b"NaN(a_1)", 8, 0x7fffffffffffffff), (b"nan(a-1)", 3, 0x7fffffffffffffff), (b"nan(", 3, 0x7fffffffffffffff),
    (b"1e400", 5, 0x7ff << 52), (b"1e-400", 6, 0), (b"2.4703282292062328e-324", 23, 1), (b".", 0, 0), (b".5", 2, 0x3fe0 << 48),
    (b"1e+", 1, 0x3ff0 << 48), (b"1d5", 1, 0x3ff0 << 48), (b"+-1", 0, 0), (b"-.0e5", 5, 1 << 63), (b"1,5", 1, 0x3ff0 << 48),
    (b"9007199254740993", 16, 0x4340 << 48), (b"0x1.fffffffffffff8p0", 20, 0x4000 << 48), (b"0x1p+", 3, 0x3ff0 << 48),
    (b"", 0, 0),
]
GOLDEN_STRTOI = [
    (0, b"0x1f", 0, 4, 31), (0, b"0x", 0, 0, 0), (0, b"0xg", 16, 0, 0), (0, b"08", 0, 1, 0), (0, b"  +7", 10, 4, 7),
    (0, b"99999999999", 10, 11, 0x7fffffff), (0, b"-99999999999", 10, 12, 0x80000000), (0, b"-1", 10, 2, 0xffffffff),
    (0, b"zz", 36, 2, 1295),
]


def build():
    os.makedirs(OUT, exist_ok=True)
    lib = os.path.join(OUT, "crt.dylib")
    inc = [a for d in ("macos/include", "macos/compat", "macos/libm", "macos/src", "host/include", "lift")
           for a in ("-I", os.path.join(REPO, "scripts", "recomp", d))]
    gen = os.path.join(REPO, "output", "recomp", "macos")
    inc += ["-I", os.path.join(gen, "gen"), "-I", os.path.join(gen, "src")]
    subprocess.run(["clang", "-std=gnu11", "-O2", "-w", "-DISAAC_NATIVE=1", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv",
                    "-shared", *inc, os.path.join(HERE, "test_numerics.c"), os.path.join(MAC, "src", "mac_math.c"),
                    os.path.join(MAC, "src", "mac_printf.c"), *glob.glob(os.path.join(MAC, "libm", "*.c")), "-o", lib], check=True)
    L = ctypes.CDLL(lib)
    for f in (L.t_area,):
        f.restype = ctypes.c_uint64
    for f in (L.t_strtod, L.t_strtoi):
        f.restype = ctypes.c_uint64
    for f in (L.t_sse2_pow, L.t_ci):
        f.restype = ctypes.c_double
    L.t_ftol.restype = ctypes.c_int64
    if not L.t_init():
        sys.exit("cannot map guest memory")
    return L


class Ours:
    def __init__(self):
        self.L, self.at = build(), None
        self.at = self.L.t_area()

    def put(self, off, b):
        ctypes.memmove(self.at + off, b, len(b))

    def fmt(self, f, args, opt, n=8000, null=False):
        self.put(0, b"\xcc" * 64)
        self.put(0x8000, f.encode() + b"\0")
        self.put(0x9000, args)
        r = self.L.t_vsprintf(opt, n, int(null))
        return r, ctypes.string_at(self.at, max(r, 0) + 1 if n == 8000 else 14)

    def strtod(self, t):
        e = ctypes.c_uint32()
        self.put(0, t + b"\0")
        v = self.L.t_strtod(ctypes.byref(e))
        return e.value, v, self.L.t_errno()

    def strtoi(self, w, t, base):
        e = ctypes.c_uint32()
        self.put(0, t + b"\0")
        v = self.L.t_strtoi(w, base, ctypes.byref(e))
        return e.value, v, self.L.t_errno()


FAILS = []


def check(ok, what, *detail):
    if not ok:
        FAILS.append(what)
        if len(FAILS) < 40:
            print("FAIL", what, *detail)


def golden(o):
    for f, a, std, leg in GOLDEN_FMT:
        for opt, want in ((STD, std), (LEGACY, leg or std)):
            got = o.fmt(f, a, opt)
            check(got == (len(want), want.encode() + b"\0"), f, got, want)
    for t, e, v in GOLDEN_STRTOD:
        got = o.strtod(t)
        check(got[:2] == (e, v), "strtod", t, got, (e, hex(v)))
    for w, t, b, e, v in GOLDEN_STRTOI:
        got = o.strtoi(w, t, b)
        check(got[:2] == (e, v), "strtol", t, got, (e, v))
    n, d = ctypes.c_uint32(), ctypes.c_double
    for wide, v, want in ((0, -85.9, -85), (0, 2147483647.9, 2147483647), (0, 2147483648., -2**31), (0, float("nan"), -2**31),
                          (1, 4294967296.7, 4294967296), (1, 1e19, -2**63), (1, float("-inf"), -2**63), (1, -0.5, 0)):
        got = o.L.t_ftol(wide, d(v), ctypes.byref(n))
        check(got == want and n.value == 4, "ftol3", v, got)
    check(o.L.t_sse2_pow(d(2), d(10)) == 1024., "pow registers")
    check(o.L.t_ci(0, d(7), d(4), d(9)) == 3., "_CIfmod order and pop")
    check(o.L.t_ci(1, d(1), d(-1), d(9)) == 2.356194490192345, "_CIatan2 order and pop")


# ---- against the DLL -------------------------------------------------------

def reference():
    if not os.path.exists(DLL):
        return None
    sys.path.insert(0, HERE)
    import ucrt_oracle as uo

    class Ref(uo.Ucrt):
        AREA = 0x50000000

        def __init__(self, path):
            super().__init__(path)
            self.ok = self.init()
            self.uc.mem_map(self.AREA, 0x100000)
            self.errno = self.call("_errno", []) if self.ok else 0

        def call(self, name, args):
            sp = uo.STK + 0xe0000 - 4 * len(args) - 4
            self.uc.mem_write(sp, struct.pack("<%dI" % (len(args) + 1), uo.CODE, *[a & 0xffffffff for a in args]))
            self.uc.mem_write(uo.CODE, b"\xf4" * 64)
            self.uc.ctl_remove_cache(uo.CODE, uo.CODE + 64)
            self.reset_fp()
            self.run(self.ex[name], sp)
            return self.uc.reg_read(uo.C.UC_X86_REG_EAX)

        def take_errno(self):
            v = self.r32(self.errno)
            self.uc.mem_write(self.errno, bytes(4))
            return v

        def fmt(self, f, args, opt, n=8000, null=False):
            b = self.AREA
            self.uc.mem_write(b, b"\xcc" * 64)
            self.uc.mem_write(b + 0x8000, f.encode() + b"\0")
            self.uc.mem_write(b + 0x9000, args)
            r = self.call("__stdio_common_vsprintf", [opt, 0, 0 if null else b, n, b + 0x8000, 0, b + 0x9000])
            r = struct.unpack("<i", struct.pack("<I", r))[0]
            return r, bytes(self.uc.mem_read(b, max(r, 0) + 1 if n == 8000 else 14))

        def strtod(self, t):
            b = self.AREA
            self.uc.mem_write(b, t + b"\0")
            self.uc.mem_write(self.errno, bytes(4))
            self.call("strtod", [b, b + 0x9000])
            end = self.r32(b + 0x9000) - b
            self.uc.mem_write(uo.CODE, b"\xdd\x1d" + struct.pack("<I", b + 0x9010) + b"\xf4")
            self.uc.ctl_remove_cache(uo.CODE, uo.CODE + 64)
            self.uc.emu_start(uo.CODE, uo.CODE + 6)
            return end, struct.unpack("<Q", self.uc.mem_read(b + 0x9010, 8))[0], self.take_errno()

        def strtoi(self, w, t, base):
            b = self.AREA
            self.uc.mem_write(b, t + b"\0")
            self.uc.mem_write(self.errno, bytes(4))
            v = self.call(("strtol", "strtoul", "strtoull")[w], [b, b + 0x9000, base])
            if w == 2:
                v |= self.uc.reg_read(uo.C.UC_X86_REG_EDX) << 32
            return self.r32(b + 0x9000) - b, v, self.take_errno()
    return Ref


def differential(o, r, n, rng):
    def dbl():
        k = rng.randrange(6)
        if k == 0:
            return struct.unpack("<d", rng.randbytes(8))[0]
        if k == 1:
            return rng.randrange(-4000, 4000) / 2. ** rng.randrange(0, 12)      # exact halves
        if k == 2:
            return round(rng.uniform(-1000, 1000), rng.randrange(0, 6))
        if k == 3:
            return struct.unpack("<f", struct.pack("<f", rng.uniform(-100, 100)))[0]
        if k == 4:
            return float(rng.randrange(-10**15, 10**15) * 10 ** rng.randrange(0, 8))
        return rng.uniform(-1, 1) * 10. ** rng.randrange(-320, 300)
    for _ in range(n):
        spec = "%" + "".join(c for c in "-+ #0" if rng.random() < .2) + rng.choice(("", "", "1", "8", "20", "30"))
        spec += rng.choice(("", ".0", ".1", ".2", ".3", ".6", ".9", ".14", ".17", ".25", ".")) + rng.choice("fFeEgGaA")
        a = D(dbl())
        for opt in (STD, LEGACY):
            x, y = o.fmt(spec, a, opt), r.fmt(spec, a, opt)
            check(x == y, "printf " + spec, a.hex(), hex(opt), x, y)
        spec = "%" + "".join(c for c in "-+ #0" if rng.random() < .2) + rng.choice(("", "1", "12")) + rng.choice(("", ".0", ".3", ".9"))
        spec += rng.choice(("", "h", "hh", "l", "ll", "I64", "I32", "z")) + rng.choice("dioxXu")
        a = struct.pack("<q", rng.choice((0, 1, -1, 8, rng.getrandbits(63) - (1 << 62), rng.randrange(-99999, 99999))))
        x, y = o.fmt(spec, a, STD), r.fmt(spec, a, STD)
        check(x == y, "printf " + spec, a.hex(), x, y)
        cap = rng.choice((0, 1, 3, 5, 6, 7))
        for opt in (0x24, 0x25, 0x26):
            x, y = o.fmt("%d", I(12345), opt, cap), r.fmt("%d", I(12345), opt, cap)
            check(x == y, "vsprintf count", cap, hex(opt), x, y)
        k = rng.randrange(4)
        if k == 0:
            t = repr(dbl()).encode()
        elif k == 1:
            t = b"%s%d.%d%s" % (rng.choice((b"", b"-", b"+", b" ")), rng.getrandbits(rng.randrange(1, 80)), rng.getrandbits(rng.randrange(1, 90)),
                                rng.choice((b"", b"e%d" % rng.randrange(-330, 310), b"e", b"E+", b"x")))
        elif k == 2:                # a halfway value written out in full
            v = struct.unpack("<d", struct.pack("<Q", rng.getrandbits(62)))[0]
            m = int(v.hex().split("p")[1])
            t = b"%d" % ((rng.getrandbits(52) | 1 << 52) * 2 + 1 << (abs(m) % 200))
        else:
            t = b"0x%x.%xp%d" % (rng.getrandbits(rng.randrange(1, 70)), rng.getrandbits(rng.randrange(1, 70)), rng.randrange(-1100, 1030))
        x, y = o.strtod(t), r.strtod(t)
        check(x == y, "strtod", t, x, y)
        t = rng.choice((b"", b" ", b"-", b"+", b"\t-")) + rng.choice((b"", b"0x", b"0", b"0X")) + rng.choice(
            (b"%d" % rng.getrandbits(rng.randrange(1, 70)), b"%x" % rng.getrandbits(rng.randrange(1, 70)), b"g", b""))
        for w in range(3):
            base = rng.choice((0, 8, 10, 16, 36))
            x, y = o.strtoi(w, t, base), r.strtoi(w, t, base)
            check(x == y, ("strtol", "strtoul", "strtoull")[w], t, base, x, y)


def libm_table(o, r, n):
    import numpy as np
    rng = np.random.default_rng(5)
    u = rng.uniform
    f = lambda x: x.astype(np.float32).astype(np.float64)
    trig = {"+-pi": u(-3.2, 3.2, n), "float +-100": f(u(-100, 100, n)), "+-12000": u(-12000, 12000, n),
            "1e-12..1": u(-1, 1, n) * 10. ** u(-12, 0, n)}
    arc = {"+-1": u(-1, 1, n), "float +-1": f(u(-1, 1, n)), "near 1": 1 - 10. ** u(-15, 0, n)}
    logs = {"0..10": u(1e-9, 10, n), "1 +- 1%": 1 + u(-.01, .01, n), "integers": rng.integers(1, 10**6, n).astype(float),
            "1e+-300": 10. ** u(-300, 300, n)}
    one = {"sin": trig, "cos": trig, "tan": trig, "asin": arc, "acos": arc,
           "atan": {"+-10": u(-10, 10, n), "1e+-9": u(-1, 1, n) * 10. ** u(-9, 9, n)},
           "exp": {"+-5": u(-5, 5, n), "+-700": u(-700, 700, n)}, "log": logs, "log10": logs,
           "sqrt": {"0..1e6": u(0, 1e6, n)}}
    two = {"float": (f(u(0, 50, n)), f(u(-4, 4, n))), "0..1 ^ int": (u(0, 1, n), rng.integers(0, 60, n).astype(float)),
           "int ^ int": (rng.integers(0, 20, n).astype(float), rng.integers(0, 9, n).astype(float)),
           "near 1": (1 + u(-.05, .05, n), u(0, 60, n))}
    rows = [(k, s, "_libm_sse2_%s_precise" % k, "xmm", x, x) for k, d in one.items() for s, x in d.items()]
    rows += [("pow", s, "_libm_sse2_pow_precise", "xmm", x, y) for s, (x, y) in two.items()]
    rows += [("fmod", "+-1e6 % +-500", "_CIfmod", "st", u(-1e6, 1e6, n), u(-500, 500, n))]
    exact = {"sin", "cos", "tan", "acos", "sqrt", "fmod"}
    print("%-6s %-14s %14s %14s" % ("", "arguments", "double differs", "float differs"))
    P = ctypes.c_void_p
    for k, s, name, mode, x, y in rows:
        w = r.vec(name, x, y, mode)
        g = np.empty_like(x)
        getattr(o.L, "v_" + k)(P(x.ctypes.data), P(np.ascontiguousarray(y).ctypes.data), P(g.ctypes.data), ctypes.c_size_t(n))
        bad = w.view(np.uint64) != g.view(np.uint64)
        fb = w.astype(np.float32).view(np.uint32) != g.astype(np.float32).view(np.uint32)
        ulp = np.abs(w.view(np.int64) - g.view(np.int64)).max()
        print("%-6s %-14s %13.4f%% %14d   max %d ulp" % (k, s, 100 * bad.mean(), fb.sum(), ulp))
        check(not (k in exact and bad.any()), "%s must be exact" % k)
        check(ulp <= 1, "%s off by more than one unit" % k)


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 50000
    o = Ours()
    golden(o)
    print("recorded ucrtbase results: %d failures" % len(FAILS))
    try:
        Ref = reference()
    except ImportError as e:
        Ref = None
        print("no differential run:", e)
    if Ref:
        r = Ref(DLL)
        differential(o, r, max(n // 10, 100), random.Random(20260101))
        print("random formats and numbers: %d failures in total" % len(FAILS))
        libm_table(o, r, n)
    print("FAILED" if FAILS else "ok")
    return bool(FAILS)


if __name__ == "__main__":
    sys.exit(main())
