"""Transcribe Intel's BSD-licensed IA-32 libm (AOSP bionic) into portable C.

Why: the game's PC build calls _libm_sse2_{sin,cos,...}_precise in Microsoft's
x86 ucrtbase.dll. Those are Intel's SSE2 routines; Intel published the same
algorithms under a 3-clause BSD licence in bionic/libm/x86. Every operation
there is an IEEE double add/mul/div/sqrt or an integer op, so transcribing the
sequence one instruction at a time gives the same bits on any CPU.

Usage:  import_intel.py <dir with the .S files> <output dir>
Source: https://android.googlesource.com/platform/bionic  tag android-9.0.0_r1
        libm/x86 (tree 99a614c17f4f84ffd3484519f2c948de07a5628c)

The output is checked in; rerun only to change the transcription.
"""
import os
import re
import sys

FUNCS = [("s_sin.S", "sin", 1), ("s_cos.S", "cos", 1), ("s_tan.S", "tan", 1),
         ("e_asin.S", "asin", 1), ("e_acos.S", "acos", 1), ("s_atan.S", "atan", 1),
         ("e_exp.S", "exp", 1), ("e_log.S", "log", 1), ("e_log10.S", "log10", 1),
         ("e_pow.S", "pow", 2)]

GPR = ("eax", "ecx", "edx", "ebx", "esi")
JCC = {"ja": "fa > fb", "jae": "fa >= fb", "jb": "fa < fb", "jbe": "fa <= fb",
       "je": "fa == fb", "jne": "fa != fb",
       "jg": "(int32_t)fa > (int32_t)fb", "jge": "(int32_t)fa >= (int32_t)fb",
       "jl": "(int32_t)fa < (int32_t)fb", "jle": "(int32_t)fa <= (int32_t)fb"}
SD = {"addsd": "+", "subsd": "-", "mulsd": "*", "divsd": "/"}
PD = {"addpd": "+", "subpd": "-", "mulpd": "*"}
BIT = {"andpd": "&", "orpd": "|", "orps": "|", "xorpd": "^", "pxor": "^",
       "pand": "&"}


def imm(s):
    return int(s[1:], 0) & 0xffffffff


class Fn:
    def __init__(self, text, name, nargs):
        self.name = name
        self.nargs = nargs
        body = text[text.index("ENTRY(%s)" % name):text.index("END(%s)" % name)]
        self.lines = body.splitlines()[1:]
        self.argoff = None
        self.out = []

    def mem(self, op):
        """-> ('s'|'t', C byte-offset expression)"""
        m = re.fullmatch(r"(-?\d*)\((%\w+)(?:,(%\w+)(?:,(\d))?)?\)", op)
        if not m:
            raise SystemExit("bad operand %r in %s" % (op, self.name))
        disp, base, idx, sc = m.groups()
        base = base[1:]
        d = disp or "0"
        if base == "esp":
            return "s", d
        e = "%s + %s" % (base, d) if base != "ebx" else d
        if idx:
            e = "%s + %s * %su" % (e, idx[1:], sc or "1")
        return "t", e

    def x(self, op):                    # xmm register or 128-bit memory operand
        if op.startswith("%xmm"):
            return op[1:]
        k, e = self.mem(op)
        return "ld16(%s, %s)" % ("S" if k == "s" else "T", e)

    def lo(self, op):                   # low double of a register or m64
        if op.startswith("%xmm"):
            return "%s[0]" % op[1:]
        k, e = self.mem(op)
        return "ldd(%s, %s)" % ("S" if k == "s" else "T", e)

    def r(self, op):                    # 32-bit integer rvalue
        if op.startswith("$"):
            return "0x%xu" % imm(op)
        if op.startswith("%"):
            return op[1:]
        k, e = self.mem(op)
        return "ld4(%s, %s)" % ("S" if k == "s" else "T", e)

    def emit(self, s):
        self.out.append("    " + s)

    def setr(self, op, e):
        if op.startswith("%"):
            self.emit("%s = %s;" % (op[1:], e))
        else:
            k, m = self.mem(op)
            assert k == "s"
            self.emit("st4(S, %s, %s);" % (m, e))

    def run(self):
        L = []
        for ln in self.lines:
            ln = ln.split("#")[0].strip()
            if ln:
                L.append(ln)
        i = 0
        returned = False
        while i < len(L):
            ln = L[i]
            i += 1
            if ln.endswith(":"):
                lab = ln[:-1]
                m = re.search(r"PACKET_(\d+)", lab)
                if m:
                    self.out.append("L%s:;" % m.group(1))
                continue
            p = ln.split(None, 1)
            op = p[0]
            a = [t.strip() for t in re.split(r",(?![^()]*\))", p[1])] if len(p) > 1 else []
            if op == "subl" and a[1] == "%esp":
                if self.argoff is None:
                    self.argoff = imm(a[0]) + 8
                    self.emit("std_(S, %d, x);" % self.argoff)
                    if self.nargs == 2:
                        self.emit("std_(S, %d, y);" % (self.argoff + 8))
                    continue
                if self.name in ("sin", "cos", "tan"):
                    self.emit("return isaac_x87_%s(x);" % self.name)
                    while not L[i].startswith("jmp"):
                        i += 1
                    i += 1
                    continue
                # asin: the argument block of a libm_error_support-style tail
                raise SystemExit("esp adjust in %s" % self.name)
            if op in ("pushl", "popl") or a and a[-1] in ("%esp", "%ebp"):
                continue
            if op == "call":
                assert a[0] == "static_func"
                continue
            if op == "stmxcsr":         # the guest's never changes: 0x1f80
                self.setr(a[0], "0x1f80u")
                continue
            if op == "ldmxcsr":         # round to nearest, already in force
                continue
            if a and a[-1] == "%ebx":   # table base (a constant here)
                continue
            if op == "movl" and a[0] == "%ebx":
                continue
            if op == "ret":
                self.emit("return st0;")
                returned = True
                continue
            self.one(op, a)
            if op == "fstcw":           # exp: the extended-precision tail
                # up to the matching fldcw restore: xmm0 = (lo*hi + hi) * 2^k
                j = i
                while not (L[j].startswith("fldcw") and "24(%esp)" in L[j]):
                    j += 1
                for t in L[i:j]:
                    q = t.split(None, 1)
                    o = q[0]
                    b = [u.strip() for u in re.split(r",(?![^()]*\))", q[1])]
                    if o[0] == "f" or "esp" in q[1] or o in ("orl",) and b[0] == "$768":
                        continue
                    self.one(o, b)
                self.emit("xmm0 = lowd(isaac_x87_scale(xmm0[0], xmm6[0], xmm4[0]));")
                i = j + 1
        assert returned
        src = "\n".join(self.out)
        return src

    def one(self, op, a):
        e = self.emit
        d = a[-1] if a else None
        dr = d[1:] if d and d.startswith("%") else None
        if op == "fstcw":
            return
        if op == "jmp":
            e("goto L%s;" % re.search(r"PACKET_(\d+)", a[0]).group(1))
        elif op in JCC:
            e("if (%s) goto L%s;" % (JCC[op], re.search(r"PACKET_(\d+)", a[0]).group(1)))
        elif op == "cmovne":
            e("if (fa != fb) %s = %s;" % (dr, self.r(a[0])))
        elif op == "fldl":
            e("st0 = %s;" % self.lo(a[0]))
        elif op == "fmull":
            e("st0 = st0 * %s;" % self.lo(a[0]))
        elif op == "fsubl":
            e("st0 = st0 - %s;" % self.lo(a[0]))
        elif op in ("movsd", "movq"):
            if dr:
                if a[0].startswith("%") and op == "movsd":
                    e("%s[0] = %s[0];" % (dr, a[0][1:]))
                else:
                    e("%s = lowd(%s);" % (dr, self.lo(a[0])))
            else:
                k, m = self.mem(d)
                assert k == "s"
                e("std_(S, %s, %s[0]);" % (m, a[0][1:]))
        elif op in ("movapd", "movdqa"):
            e("%s = %s;" % (dr, self.x(a[0])))
        elif op in SD:
            e("%s[0] = %s[0] %s %s;" % (dr, dr, SD[op], self.lo(a[0])))
        elif op in PD:
            e("%s = %s %s %s;" % (dr, dr, PD[op], self.x(a[0])))
        elif op in BIT:
            if op != "pand" and a[0] == d and BIT[op] == "^":
                e("%s = lowd(0.0);" % dr)
            else:
                e("%s = (v2d)((v2u)%s %s (v2u)%s);" % (dr, dr, BIT[op], self.x(a[0])))
        elif op in ("andnpd", "pandn"):
            e("%s = (v2d)(~(v2u)%s & (v2u)%s);" % (dr, dr, self.x(a[0])))
        elif op == "sqrtsd":
            e("%s[0] = __builtin_sqrt(%s);" % (dr, self.lo(a[0])))
        elif op == "minsd":
            e("%s[0] = %s[0] < %s ? %s[0] : %s;" % (dr, dr, self.lo(a[0]), dr, self.lo(a[0])))
        elif op == "cmpsd":
            c = {1: "<", 2: "<="}[imm(a[0])]
            e("%s = seth(%s, %s[0] %s %s ? ~0ull : 0ull);" % (dr, dr, dr, c, self.lo(a[1])))
        elif op == "ucomisd":
            # only the infinity test of tan: NaN compares "equal" on x86
            e("fa = !(%s < %s || %s > %s); fb = 1u;" % (dr + "[0]", self.lo(a[0]),
                                                    dr + "[0]", self.lo(a[0])))
        elif op == "mulss":
            e("%s = mulss(%s, %s);" % (dr, dr, a[0][1:]))
        elif op == "rcpss":
            e("%s = rcpss(%s, %s);" % (dr, dr, a[0][1:]))
        elif op == "cvttsd2si":
            e("%s = (uint32_t)(int32_t)%s;" % (dr, self.lo(a[0])))
        elif op == "cvtsi2sdl":
            e("%s[0] = (double)(int32_t)%s;" % (dr, self.r(a[0])))
        elif op == "cvttpd2dq":
            e("%s = cvttpd2dq(%s);" % (dr, a[0][1:]))
        elif op == "cvtdq2pd":
            e("%s = cvtdq2pd(%s);" % (dr, a[0][1:]))
        elif op in ("psllq", "psrlq"):
            e("%s = (v2d)((v2u)%s %s %d);" % (dr, dr, "<<" if op == "psllq" else ">>", imm(a[0])))
        elif op == "paddd":
            e("%s = (v2d)((v4u)%s + (v4u)%s);" % (dr, dr, self.x(a[0])))
        elif op == "paddq":
            e("%s = (v2d)((v2u)%s + (v2u)%s);" % (dr, dr, self.x(a[0])))
        elif op == "pshufd":
            k = imm(a[0])
            s = self.x(a[1])
            named = {0x44: "SHUF(%s, 0, 1, 0, 1)", 0xee: "SHUF(%s, 2, 3, 2, 3)",
                     0xe4: "%s"}
            e("%s = %s;" % (dr, named.get(k, "SHUF(%%s, %d, %d, %d, %d)" % (
                k & 3, k >> 2 & 3, k >> 4 & 3, k >> 6)) % s))
        elif op == "unpcklpd":
            e("%s[1] = %s;" % (dr, self.lo(a[0])))
        elif op == "unpckhpd":
            e("%s = (v2d){%s[1], %s[1]};" % (dr, dr, a[0][1:]))
        elif op == "pextrw":
            e("%s = ((v8u)%s)[%d];" % (dr, a[1][1:], imm(a[0])))
        elif op == "pinsrw":
            e("%s = insw(%s, %d, %s);" % (dr, dr, imm(a[0]), a[1][1:]))
        elif op == "movd":
            if dr.startswith("xmm"):
                e("%s = (v2d)(v4u){%s, 0, 0, 0};" % (dr, self.r(a[0])))
            else:
                e("%s = ((v4u)%s)[0];" % (dr, a[0][1:]))
        elif op == "pmovmskb":
            e("%s = movmskb(%s);" % (dr, a[0][1:]))
        elif op == "movl":
            self.setr(d, self.r(a[0]))
        elif op == "movzwl":
            k, m = self.mem(a[0])
            assert k == "s"
            e("%s = ld2(S, %s);" % (dr, m))
        elif op == "lea":
            k, m = self.mem(a[0])
            assert k == "t"
            e("%s = %s;" % (dr, m))
        elif op == "cmpl":
            e("fa = %s; fb = %s;" % (self.r(d), self.r(a[0])))
        elif op == "testl":
            e("fa = %s & %s; fb = 0u;" % (self.r(d), self.r(a[0])))
        elif op == "subl":
            e("fa = %s; fb = %s; %s = fa - fb;" % (dr, self.r(a[0]), dr))
        elif op == "sbbl":
            e("%s = %s - %s - (fa < fb);" % (dr, dr, self.r(a[0])))
        elif op in ("andl", "orl") and dr is None:
            self.setr(d, "%s %s %s" % (self.r(d), "&" if op == "andl" else "|", self.r(a[0])))
        elif op in ("addl", "andl", "orl", "xorl"):
            c = {"addl": "+", "andl": "&", "orl": "|", "xorl": "^"}[op]
            if op == "xorl" and a[0] == d:
                e("%s = 0u; fa = fb = 0u;" % dr)
            else:
                e("%s = %s %s %s; fa = %s; fb = 0u;" % (dr, dr, c, self.r(a[0]), dr))
        elif op in ("shll", "shrl", "sarl"):
            n = "(ecx & 31u)" if a[0] == "%cl" else str(imm(a[0]))
            if op == "sarl":
                e("%s = (uint32_t)((int32_t)%s >> %s);" % (dr, dr, n))
            else:
                e("%s = %s %s %s;" % (dr, dr, "<<" if op == "shll" else ">>", n))
        elif op == "negl":
            e("%s = 0u - %s;" % (dr, dr))
        elif op == "bsr":
            e("if (%s) %s = 31u - (uint32_t)__builtin_clz(%s);" % (
                a[0][1:], dr, a[0][1:]))
        else:
            raise SystemExit("unhandled %s %s in %s" % (op, a, self.name))


def table(text):
    t = text[text.index("static_const_table:"):]
    t = t[:t.index(".type\tstatic_const_table")]
    v = []
    for m in re.finditer(r"\.(long|byte|word|space)\s+([^\n#]+)", t):
        assert m.group(1) == "long", m.group(0)
        v += [int(x, 0) & 0xffffffff for x in m.group(2).split(",")]
    return v


def main():
    src, out = sys.argv[1:3]
    for fname, name, nargs in FUNCS:
        text = open(os.path.join(src, fname)).read()
        head = text[:text.index("#include")].rstrip()
        fn = Fn(text, name, nargs)
        code = fn.run()
        used = [r for r in GPR if r != "ebx" and re.search(r"\b%s\b" % r, code)]
        xm = [r for r in ("xmm%d" % i for i in range(8)) if re.search(r"\b%s\b" % r, code)]
        tab = table(text)
        rows = "\n".join("    " + " ".join("0x%08xu," % w for w in tab[i:i + 6])
                         for i in range(0, len(tab), 6))
        with open(os.path.join(out, "intel_%s.c" % name), "w") as fh:
            fh.write(head + "\n\n")
            fh.write("/* Transcribed from bionic android-9.0.0_r1 libm/x86/%s by\n"
                     " * import_intel.py; edit that script, not this file. */\n"
                     "#include \"intel_sse2.h\"\n\n" % fname)
            fh.write("static const uint32_t T[%d] __attribute__((aligned(16))) = {\n%s\n};\n\n"
                     % (len(tab), rows))
            fh.write("double isaac_intel_%s(double x%s) {\n" % (
                name, ", double y" if nargs == 2 else ""))
            fh.write("    uint8_t S[%d] __attribute__((aligned(16)));\n" % (fn.argoff + 24))
            fh.write("    uint32_t fa = 0, fb = 0%s;\n" % "".join(", %s = 0" % r for r in used))
            fh.write("    v2d %s;\n" % ", ".join("%s = {0, 0}" % r for r in xm))
            fh.write("    double st0 = 0;\n")
            fh.write(code + "\n}\n")
        print(name, len(tab), "words")


if __name__ == "__main__":
    main()
