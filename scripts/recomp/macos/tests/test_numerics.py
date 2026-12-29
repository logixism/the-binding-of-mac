"""Do lifted float instructions compute what a PC computes?

Each case is a few x86 instructions that read a 64-byte input record at [esi]
and write a 64-byte result at [edi]. The same bytes run three ways:

  lifted   through the real lifter and recomp_rt.h, natively
  rosetta  as x86-64 machine code (these encodings mean the same there)
  unicorn  in an x86-32 emulator

and every output byte is compared. Two differences are counted apart as "NaN
choice", where all sides return a NaN but not the same one:

  unicorn  picks from two NaN operands by the x87's rule even for SSE, and does
           not quiet a signalling NaN in FLD; Rosetta follows the SDM (4.8.3.5)
  rosetta  only for an x87 instruction with a NaN on the stack AND a signalling
           NaN in its memory operand: the lifter loads the operand first, which
           quiets it, so the larger of the two wins instead of the stack's

Unicorn's FISTTP m32/m64 saturates instead of storing the integer indefinite
(its FISTP is right, and Rosetta's FISTTP is), so those two are not judged by it.

  python scripts/recomp/macos/tests/test_numerics.py [vectors per case] [case]

Needs pypcode 3.3.3 and unicorn. Artifacts go to .scratch/num/test.
"""
import ctypes
import itertools
import os
import random
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", "..", ".."))
LIFT = os.path.join(REPO, "scripts", "recomp", "lift")
OUT = os.path.join(REPO, ".scratch", "num", "test")
sys.path.insert(0, LIFT)

REC = 64
IN_VA, OUT_VA, CODE_VA = 0x10000000, 0x20000000, 0x00401000
STACK_VA = 0x00800000

F32 = [0, 1, 0x7fffff, 0x800000, 0x3f800000, 0x3f000000, 0x3effffff, 0x3f000001, 0x3fc00000, 0x40200000,
       0x4b000000, 0x4b800001, 0x4effffff, 0x4f000000, 0x4f000001, 0x5effffff, 0x5f000000, 0x7f7fffff, 0x7f800000,
       0x7f800001, 0x7fa00000, 0x7fbfffff, 0x7fc00000, 0x7fc00001, 0x7fffffff, 0x33800000, 0x00000002]
F32 += [v | 0x80000000 for v in F32]
F64 = [0, 1, 0xfffffffffffff, 0x10000000000000, 0x3ff0 << 48, 0x3fe0 << 48, 0x3fdfffffffffffff, 0x3fe0000000000001,
       0x3ff8 << 48, 0x4004 << 48, 0x41dfffffffc00000, 0x41dfffffffe00000, 0x41dfffffffffffff, 0x41e0 << 48,
       0x41e0000000200000, 0x41e0000000100000, 0x40dfffc000000000, 0x40dffff000000000, 0x40e0 << 48, 0x40e0001000000000,
       0x4330 << 48, 0x4340000000000001, 0x43dfffffffffffff, 0x43e0 << 48, 0x43e0000000000001, 0x7fefffffffffffff,
       0x7ff0 << 48, 0x7ff0000000000001, 0x7ff4 << 48, 0x7ff8 << 48, 0x7ff8000000000001, 0x7fffffffffffffff,
       0x47efffffe0000000, 0x47efffffefffffff, 0x47effffff0000000, 0x36a0 << 48, 0x3690 << 48, 0x3690000000000001,
       0x380fffffffffffff, 0x3ff0000010000000, 0x3ff0000030000000, 0x3ff0000010000001]
F64 += [v | 1 << 63 for v in F64]
I32 = [0, 1, 0x7fffffff, 0x80000000, 0xffffffff, 0x01000001, 0x01000003, 0x02000002, 0x7fffffc0, 0x7fffffbf, 0xff000001]
I64 = I32 + [1 << 63, (1 << 63) - 1, (1 << 53) + 1, (1 << 53) + 3, (1 << 64) - 1, 0x4000000000000100, 0x4000000000000300]

LOAD = "0f1006" "0f104e10"        # movups xmm0,[esi]; movups xmm1,[esi+16]
STORE = "0f1107"                  # movups [edi],xmm0
EAX = "894710"                    # mov [edi+16],eax


def sse(op, regs="c1"):
    return LOAD + op + regs + STORE


CASES = []


def case(name, kind, code):
    CASES.append((name, kind, bytes.fromhex(code)))


for nm, b in (("add", "58"), ("sub", "5c"), ("mul", "59"), ("div", "5e"), ("min", "5d"), ("max", "5f")):
    for sfx, pfx, kind in (("ss", "f30f", "f32"), ("sd", "f20f", "f64"), ("ps", "0f", "f32"), ("pd", "660f", "f64")):
        if sfx == "pd" and nm in ("div", "min", "max"):
            continue              # not in either image, and not lowered by the lifter
        case(nm + sfx, kind, sse(pfx + b))
    case(nm + "ss same", "f32", sse("f30f" + b, "c0"))
    case(nm + "sd same", "f64", sse("f20f" + b, "c0"))
case("sqrtss", "f32", sse("f30f51"))
case("sqrtsd", "f64", sse("f20f51"))
for n, p in enumerate(("eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord")):
    case("cmp%sss" % p, "f32", LOAD + "f30fc2c1%02x" % n + STORE)
    case("cmp%ssd" % p, "f64", LOAD + "f20fc2c1%02x" % n + STORE)
    case("cmp%sps" % p, "f32", LOAD + "0fc2c1%02x" % n + STORE)
FLAGS = "9f" + EAX                # lahf; mov [edi+16],eax
for nm, op, kind in (("comiss", "0f2fc1", "f32"), ("ucomiss", "0f2ec1", "f32"),
                     ("comisd", "660f2fc1", "f64"), ("ucomisd", "660f2ec1", "f64")):
    case(nm, kind, "31c0" + LOAD + op + FLAGS)
for nm, op, kind in (("cvttss2si", "f30f2cc0", "f32"), ("cvtss2si", "f30f2dc0", "f32"),
                     ("cvttsd2si", "f20f2cc0", "f64"), ("cvtsd2si", "f20f2dc0", "f64")):
    case(nm, kind, LOAD + op + EAX)
case("cvttps2dq", "f32", sse("f30f5b"))
case("cvtdq2ps", "i32", sse("0f5b"))
case("cvtdq2ps same", "i32", sse("0f5b", "c0"))
case("cvtdq2pd", "i32", sse("f30fe6"))
case("cvtdq2pd same", "i32", sse("f30fe6", "c0"))
case("cvtps2pd", "f32", sse("0f5a"))
case("cvtps2pd same", "f32", sse("0f5a", "c0"))
case("cvtpd2ps", "f64", sse("660f5a"))
case("cvtpd2ps same", "f64", sse("660f5a", "c0"))
case("cvtss2sd", "f32", sse("f30f5a"))
case("cvtsd2ss", "f64", sse("f20f5a"))
case("cvtsi2ss", "i32", LOAD + "f30f2a06" + STORE)
case("cvtsi2sd", "i32", LOAD + "f20f2a06" + STORE)
# x87 at 53-bit precision: fld a; fld b (or op m); store as double and float
CW = "d92f"                       # fldcw [edi]: the driver leaves 0x027f there
for nm, op in (("fadd", "dec1"), ("fsub", "dee9"), ("fsubr", "dee1"), ("fmul", "dec9"), ("fdiv", "def9"), ("fdivr", "def1")):
    case(nm + "p f64", "x64", CW + "dd06" "dd4610" + op + "dd1f")
    case(nm + "p f32", "f32", CW + "d906" "d94610" + op + "d91f")
for nm, r in (("fadd", 0), ("fmul", 1), ("fsub", 4), ("fsubr", 5), ("fdiv", 6), ("fdivr", 7)):
    m = "%02x10" % (0x46 | r << 3)
    case(nm + " m64", "x64", CW + "dd06" + "dc" + m + "dd1f")
    case(nm + " m32", "f32", CW + "d906" + "d8" + m + "d91f")
    if nm != "fdivr":             # an integer zero divided into gives the same as above
        case("fi" + nm[1:] + " m32", "x64i", CW + "dd06" + "da" + m + "dd1f")
case("fld/fstp m64", "f64", CW + "dd06" "dd1f")
case("fld m64/fstp m32", "f64", CW + "dd06" "d91f")
case("fld m32/fstp m64", "f32", CW + "d906" "dd1f")
case("fchs", "f64", CW + "dd06" "d9e0" "dd1f")
case("fabs", "f64", CW + "dd06" "d9e1" "dd1f")
case("fsqrt", "f64", CW + "dd06" "d9fa" "dd1f")
case("frndint", "f64", CW + "dd06" "d9fc" "dd1f")
case("fisttp m16", "f64", CW + "dd06" "df0f")
case("fisttp m32", "f64", CW + "dd06" "db0f")
case("fisttp m64", "f64", CW + "dd06" "dd0f")
case("fistp m16", "f64", CW + "dd06" "df1f")
case("fistp m32", "f64", CW + "dd06" "db1f")
case("fistp m64", "f64", CW + "dd06" "df3f")
case("fild m32", "i32", CW + "db06" "dd1f")
case("fild m64", "i53", CW + "df2e" "dd1f")
case("fcomip", "f64", CW + "31c0" "dd06" "dd4610" "dff1" + FLAGS + "ddd8")


# ---- vectors ---------------------------------------------------------------

def vectors(kind, n, rng):
    """n records: every pair of edge values first, then random bits."""
    if kind == "f32":
        w, edge = "<I", F32
    elif kind in ("i32", "x64i"):
        w, edge = "<I", I32
    elif kind == "i53":
        w, edge = "<Q", [v & 0x1fffffffffffff for v in I64]
    else:
        w, edge = "<Q", F64
    lanes = 16 // struct.calcsize(w)
    if kind == "x64i":            # a double at [esi], an int32 at [esi+16]
        pairs = [struct.pack("<QQI44x", a, 0, b) for a in F64 for b in I32]
    else:
        pairs = []
        for i, (a, b) in enumerate(itertools.product(edge, edge)):
            # rotate other edges through the upper lanes so packed forms see them too
            xs = [a] + [edge[(i + 7 * k) % len(edge)] for k in range(1, lanes)]
            ys = [b] + [edge[(i // len(edge) + 5 * k) % len(edge)] for k in range(1, lanes)]
            pairs.append(b"".join(struct.pack(w, v) for v in xs + ys) + bytes(32))
    out = bytearray(b"".join(pairs))
    more = max(n - len(pairs), 0)
    rnd = bytearray(rng.randbytes(more * REC))
    if kind in ("f64", "x64", "x64i", "f32"):
        # a third of the random operands get exponents near each other and near
        # the integer range, where rounding and conversions have work to do
        step = 8 if kind != "f32" else 4
        for i in range(0, len(rnd), REC * 3):
            for o in range(0, 32, step):
                if step == 8:
                    v = struct.unpack_from("<H", rnd, i + o + 6)[0]
                    struct.pack_into("<H", rnd, i + o + 6, (v & 0x800f) | (0x3f0 + v % 0x60 if v % 7 else 0x3fe) << 4)
                else:
                    v = struct.unpack_from("<H", rnd, i + o + 2)[0]
                    struct.pack_into("<H", rnd, i + o + 2, (v & 0x807f) | (0x74 + v // 7 % 0x30) << 7)
    if kind == "i53":
        for i in range(0, len(rnd), REC):
            v = struct.unpack_from("<Q", rnd, i)[0]
            struct.pack_into("<Q", rnd, i, v >> 11)
    if kind in ("x64", "x64i"):
        out, rnd = keep_double_range(out, kind), keep_double_range(rnd, kind)
    return bytes(out + rnd)


def keep_double_range(buf, kind):
    """The double model of the x87 has no exponents beyond a double's: an
    intermediate that overflows or goes subnormal is rounded once more on real
    hardware when stored, or not at all. Documented, and kept out of the
    vectors by drawing the exponents that could reach it back in."""
    for i in range(0, len(buf), REC):
        for o in ((0, 16) if kind == "x64" else (0,)):
            v = struct.unpack_from("<Q", buf, i + o)[0]
            e = v >> 52 & 0x7ff
            if e != 0x7ff and v << 1 & 0xffffffffffffffff and not 0x210 <= e <= 0x5ef:
                struct.pack_into("<Q", buf, i + o, v & ~(0x7ff << 52) | (0x210 + e % 0x3e0) << 52)
    return buf


# ---- lifted ----------------------------------------------------------------

class Blob:
    def __init__(self, data):
        self.data = data

    def read(self, va, n):
        off = va - CODE_VA
        if not 0 <= off < len(self.data):
            raise ValueError("outside blob")
        return self.data[off:off + n]


DRIVER = """
#include <sys/mman.h>
#include <stddef.h>
void isaac_dump_regs(const struct CpuState *s, const char *t) { (void)s; (void)t; }
void isaac_stub_report(void) {}
double emscripten_get_now(void) { return 0; }
void emscripten_force_exit(int c) { exit(c); }
const uint32_t g_dva[1] = {0};
const uint32_t g_ndispatch = 0;
static void (*const T[])(CpuState *restrict) = { %(names)s };
int numerics_map(void) {
  const uint32_t at[] = {%(in)#x, %(out)#x, %(stack)#x - 0x10000};
  for (int i = 0; i < 3; i++)
    if (mmap(RECOMP_PTR(at[i]), i == 2 ? 0x20000 : %(size)d, PROT_READ | PROT_WRITE,
             MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == MAP_FAILED) return 0;
  return 1;
}
void numerics_run(int c, const uint8_t *in, uint8_t *out, uint32_t n) {
  memcpy(RECOMP_PTR(%(in)#x), in, (size_t)n * 64);
  memset(RECOMP_PTR(%(out)#x), 0, (size_t)n * 64);
  CpuState s;
  memset(&s, 0, sizeof s);
  for (uint32_t i = 0; i < n; i++) {
    s.ESI = %(in)#xu + 64 * i; s.EDI = %(out)#xu + 64 * i; s.ESP = %(stack)#xu;
    MEMW16(s.EDI, 0x27f);
    T[c](&s);
  }
  memcpy(out, RECOMP_PTR(%(out)#x), (size_t)n * 64);
}
"""


def build_lifted(size):
    import pypcode
    from pypcode import OpCode
    from emit import gen_state_header
    from lift import Decoder, FuncEmitter, RegMap
    ctx = pypcode.Context("x86:LE:32:default")
    rm = RegMap(ctx)
    with open(os.path.join(OUT, "recomp_state.h"), "w") as fh:
        fh.write(gen_state_header(rm)[0])
    src, wide = [], {}
    for i, (_, _, code) in enumerate(CASES):
        dec = Decoder(Blob(code + b"\xc3" + b"\x90" * 16), ctx)
        body, va = {}, CODE_VA
        while True:
            ln, ops = dec.at(va)
            body[va] = (ln, ops)
            if any(o.opcode == OpCode.RETURN for o in ops):
                break
            va += ln
        em = FuncEmitter(rm, "case_%d" % i, CODE_VA, body,
                         dict(local_flags=True, max_insns=64, state_only=False, imports={}, shim_table=None,
                              trace_va=False), {})
        src.append(em.run())
        wide.update((nm, max(wide.get(nm, 0), ar)) for nm, ar in em.callother_wide)
    decl = ["void recomp_otherw_%s(CpuState *restrict s, uint8_t *out, unsigned outsz%s);" % (
        nm, "".join(", const uint8_t *a%d, unsigned a%dsz" % (k, k) for k in range(ar))) for nm, ar in sorted(wide.items())]
    path = os.path.join(OUT, "lifted.c")
    with open(path, "w") as fh:
        fh.write('#include "recomp_state.h"\n#include "recomp_rt.h"\n' + "\n".join(decl) + "\n" + "\n\n".join(src) + DRIVER % {
            "names": ", ".join("case_%d" % i for i in range(len(CASES))), "in": IN_VA, "out": OUT_VA,
            "stack": STACK_VA, "size": size})
    lib = os.path.join(OUT, "lifted.dylib")
    subprocess.run(["clang", "-std=gnu11", "-O2", "-w", "-DISAAC_NATIVE=1", "-ffp-contract=off", "-fno-strict-aliasing",
                    "-fwrapv", "-shared", "-I", OUT, "-I", LIFT, "-I", os.path.join(HERE, "..", "compat"), path,
                    os.path.join(LIFT, "recomp_rt.c"), "-o", lib], check=True)
    return ctypes.CDLL(lib)


# ---- Rosetta ---------------------------------------------------------------

def build_rosetta():
    path = os.path.join(OUT, "rosetta.c")
    with open(path, "w") as fh:
        fh.write("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <stdint.h>\n")
        for i, (_, _, code) in enumerate(CASES):
            fh.write("static void c%d(const void *in, void *out) { __asm__ volatile(\"fninit\\n.byte %s\\n\""
                     "::\"S\"(in),\"D\"(out):\"rax\",\"xmm0\",\"xmm1\",\"memory\",\"cc\"); }\n"
                     % (i, ",".join("0x%02x" % b for b in code)))
        fh.write("static void (*const T[])(const void *, void *) = {%s};\n" % ",".join("c%d" % i for i in range(len(CASES))))
        fh.write("int main(int c, char **v) { FILE *f = fopen(v[2], \"rb\"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);\n"
                 "char *in = malloc(n), *out = calloc(n, 1); if (fread(in, 1, n, f) != (size_t)n) return 1; int k = atoi(v[1]);\n"
                 "for (long i = 0; i < n; i += 64) { uint16_t w = 0x27f; memcpy(out + i, &w, 2); T[k](in + i, out + i); }\n"
                 "return fwrite(out, 1, n, stdout) != (size_t)n; }\n")
    exe = os.path.join(OUT, "rosetta")
    r = subprocess.run(["clang", "-arch", "x86_64", "-O1", "-w", path, "-o", exe])
    if r.returncode or subprocess.run(["arch", "-x86_64", "/usr/bin/true"], capture_output=True).returncode:
        return None
    return exe


# ---- Unicorn ---------------------------------------------------------------

def unicorn_run(code, data):
    import unicorn
    from unicorn import x86_const as C
    n = len(data) // REC
    uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_32)
    size = (len(data) + 0xffff) & ~0xffff
    uc.mem_map(IN_VA, size)
    uc.mem_map(OUT_VA, size)
    uc.mem_map(CODE_VA & ~0xfff, 0x2000)
    uc.mem_write(IN_VA, data)
    uc.mem_write(OUT_VA, (struct.pack("<H", 0x27f) + bytes(REC - 2)) * n)
    body = b"\xdb\xe3" + code + b"\x83\xc6\x40\x83\xc7\x40\x4b"
    body += b"\x0f\x85" + struct.pack("<i", -(len(body) + 6)) + b"\xf4"
    uc.mem_write(CODE_VA, body)
    cr0 = uc.reg_read(C.UC_X86_REG_CR0)
    uc.reg_write(C.UC_X86_REG_CR0, (cr0 & ~4) | 2)
    uc.reg_write(C.UC_X86_REG_CR4, uc.reg_read(C.UC_X86_REG_CR4) | 3 << 9)
    uc.reg_write(C.UC_X86_REG_MXCSR, 0x1f80)
    for r, v in ((C.UC_X86_REG_ESI, IN_VA), (C.UC_X86_REG_EDI, OUT_VA), (C.UC_X86_REG_EBX, n)):
        uc.reg_write(r, v)
    uc.emu_start(CODE_VA, CODE_VA + len(body) - 1)
    return bytes(uc.mem_read(OUT_VA, n * REC))


UNICORN_WRONG = {"fisttp m32", "fisttp m64"}


# ---- comparison ------------------------------------------------------------

def is_nan(b):
    if len(b) == 4:
        return int.from_bytes(b, "little") & 0x7fffffff > 0x7f800000
    return int.from_bytes(b, "little") & (1 << 63) - 1 > 0x7ff << 52


def compare(kind, got, want):
    """-> (records that differ, of those only in which NaN was chosen, first)"""
    if got == want:
        return 0, 0, None
    bad = nan = 0
    first = None
    for i in range(0, len(got), REC):
        g, w = got[i:i + REC], want[i:i + REC]
        if g == w:
            continue
        bad += 1
        # a double result may sit in either width's lanes (cvtpd2ps, fstp m32)
        if any(all(g[o:o + s] == w[o:o + s] or (is_nan(g[o:o + s]) and is_nan(w[o:o + s])) for o in range(0, REC, s))
               for s in (4, 8)):
            nan += 1
        elif first is None:
            first = i
    return bad, nan, first


def main():
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
    only = sys.argv[2] if len(sys.argv) > 2 else None
    os.makedirs(OUT, exist_ok=True)
    size = (max(n, 8000) * REC + 0xffff) & ~0xffff
    lib = build_lifted(size)
    if not lib.numerics_map():
        sys.exit("cannot map guest memory")
    ros = build_rosetta()
    if not ros:
        print("Rosetta 2 is not available: only Unicorn is compared")
    cache, failed, nan_total, total = {}, [], 0, 0
    for i, (name, kind, code) in enumerate(CASES):
        if only and only != name:
            continue
        if kind not in cache:
            cache[kind] = vectors(kind, n, random.Random(20260101))
            with open(os.path.join(OUT, kind + ".bin"), "wb") as fh:
                fh.write(cache[kind])
        data = cache[kind]
        out = ctypes.create_string_buffer(len(data))
        lib.numerics_run(i, data, out, len(data) // REC)
        got = out.raw
        line = "%-18s %8d vectors" % (name, len(data) // REC)
        refs = [("rosetta", subprocess.run([ros, str(i), os.path.join(OUT, kind + ".bin")], capture_output=True,
                                           check=True).stdout)] if ros else []
        if name not in UNICORN_WRONG or not ros:
            refs.append(("unicorn", unicorn_run(code, data)))
        x87_mem = name.startswith("f") and name.endswith((" m32", " m64"))
        for who, want in refs:
            bad, nan, first = compare(kind, got, want)
            hard = bad if who == "rosetta" and not x87_mem else bad - nan
            nan_total += bad - hard
            line += "  %s %d" % (who, hard) + (" (+%d NaN choice)" % (bad - hard) if bad - hard else "")
            if hard:
                at = first if first is not None else next(k for k in range(0, len(got), REC) if got[k:k + REC] != want[k:k + REC])
                line += "\n    in %s\n    %s %s\n    lifted  %s" % (data[at:at + 32].hex(), who, want[at:at + 24].hex(), got[at:at + 24].hex())
                failed.append(name)
        total += len(data) // REC
        print(line, flush=True)
    print("%d vectors, %d failing cases%s; %d NaN choices" % (
        total, len(set(failed)), " " + ", ".join(sorted(set(failed))) if failed else "", nan_total))
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
