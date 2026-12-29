#!/usr/bin/env python3
"""Differential test of the lifted code against the original machine code.

    P=.scratch/tc/venv/bin/python; O=scripts/recomp/macos/tests/oracle/sweep.py
    $P $O                     build the oracle, run the sweep and the Lua session, triage, report
    $P $O --quick             one case in twelve, no Lua session
    $P $O build               snapshot the lifted objects and link the oracle
    $P $O case f 5a1230 7     one case again: f = function entry, b = mid-function block, then VA and seed
    $P $O trace f 5a1230 7    the same in lockstep, naming the first instruction the two disagree on
    $P $O lua                 only the Lua session
    $P $O report              the report again, from the results the last sweep left
    $P $O mutants             after a sweep: does it notice 300 deliberately wrong x86 instructions?

Each case runs one start address twice from the same registers, stack and
memory: the original bytes in Unicorn, and the lifted objects of the real build
natively. A start is a function entry, or an address inside a function that the
lifter can re-enter at (where a call returns), which reaches code no made-up
argument would lead to. harness.c describes the memory model and what is
compared; models.c the stand-ins for DLL imports.

Everything derived goes to .scratch/oracle. Objects are taken from the main
build when their recorded key matches the sources, and compiled here otherwise.
"""
from __future__ import annotations

import argparse
import bisect
import collections
import json
import os
import re
import shutil
import signal
import sqlite3
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
MACOS = HERE.parents[1]
sys.path.insert(0, str(MACOS))
import build                                                                    # noqa: E402

ROOT = build.ROOT
WORK = ROOT / ".scratch" / "oracle"
SNAP, INC, OBJ, GEN, OUT = WORK / "src", WORK / "inc", WORK / "obj", WORK / "gen", WORK / "out"
EXE = WORK / "oracle"
JOBS = 3
IMG_LO, IMG_HI = 0x400000, 0xDB8000
IMAGES = ((build.EXE, 0x400000), (build.LUA_DLL, build.LUA_BASE))


SRC_INC = ["-I", str(INC / "5"), "-I", str(INC / "4")]                          # lifted_decls.h, recomp_rt.h


def unicorn_dir():
    return next((build.TC / "venv/lib").glob("python3*/site-packages/unicorn"))


def index_db(image=None):
    return sqlite3.connect(ROOT / "output/decomp" / build.sha(image or build.EXE)[:12] / "index/pe-index.sqlite")


def is_table(va):
    """The disassembly index has jump-table or index bytes there, not an instruction."""
    return not index_db(build.LUA_DLL if va >= build.LUA_BASE else build.EXE).execute("select 1 from insn where va=?", (va,)).fetchone()


def pe_sections(data):
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec, opt = struct.unpack_from("<H12xH", data, pe + 6)
    for i in range(nsec):
        o = pe + 24 + opt + 40 * i
        yield (data[o:o + 8].rstrip(b"\0").decode(), *struct.unpack_from("<IIII", data, o + 8))


def make_image():
    img = bytearray(IMG_HI - IMG_LO)
    for path, base in IMAGES:
        data = path.read_bytes()
        img[base - IMG_LO:base - IMG_LO + 0x400] = data[:0x400]
        for _, vsize, rva, rsize, raw in pe_sections(data):
            n = min(vsize, rsize)
            img[base + rva - IMG_LO:base + rva - IMG_LO + n] = data[raw:raw + n]
    return bytes(img)


# ------------------------------------------------------------------ build --

def snapshot():
    """Clone a consistent set of lifted sources and objects -> number compiled here."""
    for d in (SNAP, OBJ, GEN, OUT):
        d.mkdir(parents=True, exist_ok=True)
    inc_dirs = (MACOS / "include", MACOS / "compat", build.HOST / "include", build.GEN, build.LIFT, build.SRC, MACOS / "libm")

    def headers(*dirs):                                            # the keys of build.py's stage_compile
        return build.digest(*[p.read_bytes() for d in dirs for p in sorted(d.glob("**/*.h")) if p.name not in getattr(build, "OWN", ())])
    lift_h, host_h = headers(build.LIFT, build.SRC), headers(*inc_dirs)
    want = [(s, f) for s, f in build.sources()
            if s.name.startswith("lifted_") or s.name in ("dispatch_tbl.c", "stubs.c", "recomp_rt.c", "mac_math.c")
            or s.parent == MACOS / "libm"]
    # headers too: the compiles below must not see an edit made meanwhile
    for i, d in enumerate(inc_dirs):
        shutil.copytree(d, INC / str(i), dirs_exist_ok=True, ignore=lambda at, names: [n for n in names if (Path(at) / n).is_file() and not n.endswith(".h")])
    snap_inc = [a for i in range(len(inc_dirs)) for a in ("-I", str(INC / str(i)))]
    # what decides an object here: declarations of other functions do not
    core = build.digest(*[p.read_bytes() for p in sorted(INC.glob("**/*.h"))
                          if p.name not in ("lifted_decls.h", "dispatch_tbl.h", "shim_decls.h", "mac_build.h")])
    every = build.digest(*[p.read_bytes() for p in sorted(INC.glob("**/*.h"))])
    todo, reused = [], 0
    for src, flags in want:
        cmd = ["clang", "-c", *build.CFLAGS, *flags, *build.includes(), str(src), "-o", str(build.OBJ / (src.stem + ".o"))]
        text = src.read_bytes()
        full, key = build.digest(lift_h if src.name.startswith("lifted_") else host_h, " ".join(cmd), text), build.digest(core if src.name.startswith("lifted_") else every, " ".join(cmd), text)
        obj, rec = OBJ / (src.stem + ".o"), OBJ / (src.stem + ".key")
        (SNAP / src.name).write_bytes(text)
        if obj.exists() and rec.exists() and rec.read_text() == key:
            continue
        theirs = build.OBJ / (src.stem + ".key")
        if theirs.exists() and theirs.read_text() == full:
            subprocess.run(["cp", "-c", str(build.OBJ / obj.name), str(obj)], check=True)
            if theirs.exists() and theirs.read_text() == full:
                rec.write_text(key)
                reused += 1
                continue
        todo.append((src, ["clang", "-c", *build.CFLAGS, *flags, *snap_inc, str(SNAP / src.name), "-o", str(obj)], rec, key))
    (GEN / "units.json").write_text(json.dumps(sorted(s.stem for s, _ in want)))    # older files stay, unused
    if todo:
        print("build    %d objects from the main build, compiling %d here" % (reused, len(todo)), flush=True)
    todo.sort(key=lambda t: -t[0].stat().st_size)

    def one(t):
        t[2].write_text("")
        r = subprocess.run(t[1], capture_output=True, text=True)
        if r.returncode:
            sys.exit("%s: %s" % (t[0].name, r.stderr[-2000:]))
        t[2].write_text(t[3])
    with ThreadPoolExecutor(JOBS) as pool:
        list(pool.map(one, todo))
    return len(todo)


FN = re.compile(rb"^void sub_([0-9a-f]{8})\(CpuState \*restrict s\) \{$", re.M)
CASE = re.compile(rb"^    case 0x([0-9a-f]{8})u: goto L_[0-9a-f]{8};\r?$", re.M)


def units():
    return json.loads((GEN / "units.json").read_text())


def index_source():
    """-> ({function: [file, start, end]}, {re-entry address: function}), cached per snapshot"""
    files = [SNAP / (u + ".c") for u in units() if u.startswith("lifted_")]
    key = build.digest(*[(OBJ / (f.stem + ".key")).read_text() for f in files])
    cache = GEN / "index.json"
    if cache.exists():
        d = json.loads(cache.read_text())
        if d["key"] == key:
            return {int(k): v for k, v in d["fns"].items()}, {int(k): v for k, v in d["blocks"].items()}
    fns, blocks = {}, {}
    for f in files:
        data = f.read_bytes()
        at = [(m.start(), int(m[1], 16)) for m in FN.finditer(data)] + [(len(data), 0)]
        for (a, va), (b, _) in zip(at, at[1:]):
            fns[va] = [f.name, a, b]
            for m in CASE.finditer(data, a, b):
                blocks[int(m[1], 16)] = va
    cache.write_text(json.dumps({"key": key, "fns": fns, "blocks": blocks}))
    return fns, blocks


def c_str(s):
    return '"%s"' % s.replace("\\", "\\\\").replace('"', '\\"').replace("??", "?\\?")


def gen_imports():
    game = json.loads((build.OUT / "host" / "shim-table.json").read_text())
    lua = json.loads((build.GEN / "lua-shim-table.json").read_text())["imports"]
    slots = json.loads((build.GEN / "lua-imports.json").read_text())["symbols"]
    glue = (build.GEN / "lua_glue.c").read_text()
    lua_fn = {m[1]: int(m[2], 16) for m in re.finditer(r"void (imp_lua5_3_3r__\w+)\(CpuState \*restrict s\) \{\s*sub_([0-9a-f]{8})\(s\);", glue)}
    rows, seen, token = [], set(), 0x02090000
    for i in game["imports"] + game["dynamicImports"]:
        rows.append((i["shimVa"], i["iatSlotVa"] or 0, i["argBytes"], lua_fn.get(i["cident"], 0), i["symbol"], i["cident"]))
        seen.add(i["cident"])
    known = {r[5]: r[0] for r in rows}
    for i, s in zip(lua, slots, strict=True):
        if i["cident"] in known:                       # the slot of a second module, the same function
            rows.append((known[i["cident"]], int(s["iatVa"], 16), i["argBytes"], 0, s["symbol"], i["cident"]))
            continue
        token += 16
        rows.append((token, int(s["iatVa"], 16), i["argBytes"], 0, s["symbol"], i["cident"]))
    out = ['#include "oracle.h"', "void orc_import(CpuState *restrict s, unsigned i);", "extern uint32_t recomp_jmp_pending;",
           "void recomp_run_pending(CpuState *restrict s);"]
    done = set()
    for n, (_, _, _, target, _, ident) in enumerate(rows):
        if ident in done:
            continue
        done.add(ident)
        if target:
            out.append("void sub_%08x(CpuState *restrict s);" % target)
            out.append("void %s(CpuState *restrict s) { sub_%08x(s); if (recomp_jmp_pending) recomp_run_pending(s); s->ESP -= 4u; }" % (ident, target))
        else:
            out.append("void %s(CpuState *restrict s) { orc_import(s, %du); }" % (ident, n))
    out.append("Import orc_imports[] = {")
    out += ["  { 0x%08xu, 0x%08xu, %du, 0x%08xu, %s, 0 }," % (t, s, a, l, c_str(n)) for t, s, a, l, n, _ in rows]
    out += ["};", "const unsigned orc_nimports = sizeof orc_imports / sizeof orc_imports[0];"]
    (GEN / "imports_gen.c").write_text("\n".join(out) + "\n")


def gen_tables(fns):
    img = make_image()
    (GEN / "image.bin").write_bytes(img)
    lo, hi = 0xB43000, 0xC29000
    words = struct.unpack_from("<%dI" % ((hi - lo) // 4), img, lo - IMG_LO)
    vt = [lo + 4 * i for i in range(1, len(words))
          if words[i] in fns and lo <= words[i - 1] < hi and words[(words[i - 1] - lo) // 4] == 0 and not words[i - 1] & 3]
    (GEN / "vtables.bin").write_bytes(struct.pack("<%dI" % len(vt), *vt))
    import pefile
    dll = pefile.PE(str(build.LUA_DLL))
    (GEN / "lua_syms.h").write_text("".join("#define VA_%s 0x%08xu\n" % (e.name.decode(), build.LUA_BASE + e.address)
                                            for e in dll.DIRECTORY_ENTRY_EXPORT.symbols if e.name))
    return len(vt)


def link():
    uni = unicorn_dir()
    inc = [*SRC_INC, "-I", str(GEN), "-I", str(HERE), "-I", str(MACOS / "libm"), "-I", str(uni / "include")]
    objs = []
    # mac_math.c only for the lifter's x87 helpers: its imports are models here
    subprocess.run(["ld", "-r", "-arch", "arm64", "-exported_symbol", "_isaac_x87_ftol3*",
                    "-o", str(OBJ / "math_helpers.o"), str(OBJ / "mac_math.o")], check=True, capture_output=True)
    for src in (HERE / "harness.c", HERE / "models.c", HERE / "lua_session.c", GEN / "imports_gen.c"):
        o = OBJ / ("oracle_%s.o" % src.stem)
        subprocess.run(["clang", "-c", "-O2", "-g1", "-std=gnu11", "-Wall", "-ffp-contract=off", "-fno-strict-aliasing", *inc,
                        str(src), "-o", str(o)], check=True)
        objs.append(o)
    objs += [OBJ / (u + ".o") for u in units() if u != "mac_math"] + [OBJ / "math_helpers.o"]
    r = subprocess.run(["clang", "-arch", "arm64", "-o", str(EXE), *map(str, objs), str(uni / "lib/libunicorn.2.dylib"),
                        "-Wl,-rpath," + str(uni / "lib"), "-Wl,-stack_size,0x20000000"], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr[-6000:])


def do_build():
    t0 = time.time()
    n = snapshot()
    fns, blocks = index_source()
    gen_imports()
    nvt = gen_tables(fns)
    link()
    print("build    %d functions, %d re-entry points, %d vtables, %d objects compiled here, %.0f s"
          % (len(fns), len(blocks), nvt, n, time.time() - t0), flush=True)
    return fns, blocks


# --------------------------------------------------------- disassembly ----

class Code:
    def __init__(self):
        import capstone
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.img = make_image()

    def at(self, va):
        i = next(self.cs.disasm(self.img[va - IMG_LO:va - IMG_LO + 16], va, 1), None)
        return i

    def text(self, va):
        i = self.at(va) if IMG_LO <= va < IMG_HI else None
        return "%s %s" % (i.mnemonic, i.op_str) if i else "?"

    def block(self, va, size):
        for i in self.cs.disasm(self.img[va - IMG_LO:va - IMG_LO + size], va):
            yield i.address, i.mnemonic


# ------------------------------------------------------------- tracing ----

FLAGS = ("CF", "PF", "AF", "ZF", "SF", "OF", "DF")
LOCAL = re.compile(r"^  uint(?:8|16|32|64)_t (\w+) = s->\1;$", re.M)


def traced_source(fns, names):
    """The functions `names`, reporting their registers before every instruction."""
    names = set(names)
    out = ['#include "lifted_decls.h"', "void orc_va(uint32_t va, CpuState *restrict s);",
           "extern struct { uint8_t CF, PF, AF, ZF, SF, OF, DF; } orc_fl;", "#undef RECOMP_VA"]
    out += ["static void tr_%08x(CpuState *restrict s);" % n for n in sorted(names)]
    for n in sorted(names):
        name, a, b = fns[n]
        with open(SNAP / name, "rb") as f:
            f.seek(a)
            text = f.read(b - a).decode()
        regs = [r for r in LOCAL.findall(text) if r != "EIP"]
        spill = " ".join(("orc_fl.%s = %s;" if r in FLAGS else "s->%s = %s;") % (r, r) for r in regs
                         if r in FLAGS or r not in ("TF", "IF", "NT", "RF", "VM", "AC", "VIF", "VIP", "ID"))
        text = text.replace("void sub_%08x(" % n, "static void tr_%08x(" % n, 1)
        text = re.sub(r"\bsub_([0-9a-f]{8})\(s\);", lambda m: ("tr_%s(s);" if int(m[1], 16) in names else "sub_%s(s);") % m[1], text)
        text = text.replace("\r", "")
        # a jump lands on the label, which the lifter puts behind the mark of its instruction
        text = re.sub(r"^  RECOMP_VA\((0x[0-9a-f]+u)\);\n((?:  case 0x[0-9a-f]+u: ;\n)?(?:L_[0-9a-f]{8}: ;\n)?)", r"\2  TR(\1);\n", text, flags=re.M)
        out.append("#define TR(v) do { %s orc_va((v), s); } while (0)\n%s\n#undef TR" % (spill, text))
    out.append("typedef void (*fn_t)(CpuState *restrict);\nfn_t orc_trace_fn(uint32_t va) {\n  switch (va) {")
    out += ["  case 0x%08xu: return tr_%08x;" % (n, n) for n in sorted(names)]
    return "\n".join(out)


def run_oracle(*args, timeout=300):
    r = subprocess.run([str(EXE), str(GEN), *map(str, args)], capture_output=True, text=True, timeout=timeout)
    said = "".join("SAID %s\n" % l for l in r.stderr.splitlines() if l.startswith("recomp:"))
    return r.stdout + said + ("" if r.returncode in (0, 1) else "EXIT %d %s\n" % (r.returncode, r.stderr[-300:]))


def trace(fns, blocks, kind, va, seed):
    """-> the lockstep report of one case"""
    first = run_oracle("trace", kind, "%x" % va, seed)
    head = "".join(l + "\n" for l in first.splitlines() if not l.startswith("V "))
    if "SMASHED" in first:
        return head
    vas = {int(l[2:], 16) for l in first.splitlines() if l.startswith("V ")}
    start = blocks[va] if kind == "b" else va
    used = {v for v in vas if v in fns} | {start}
    jumps = {blocks[v] for v in vas if v in blocks and blocks[v] not in used}     # entered only at a block
    d = WORK / "trace"
    d.mkdir(exist_ok=True)
    stem = "%s_%08x_%s" % (kind, va, seed)
    text = traced_source(fns, used | {j for j in jumps if j in fns})
    text += "".join("\n  case 0x%08xu: return tr_%08x;" % (v, blocks[v]) for v in [va] if kind == "b" and va not in used)
    text += "\n  }\n  return 0;\n}\n"
    (d / (stem + ".c")).write_text(text)
    try:
        r = subprocess.run(["clang", "-dynamiclib", "-undefined", "dynamic_lookup", "-O0", "-w", "-Wno-implicit-function-declaration", "-std=gnu11", "-DISAAC_NATIVE=1",
                        "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv", "-DRECOMP_MEM_CHECK=0", "-DRECOMP_CALL_IC=0",
                        *SRC_INC, str(d / (stem + ".c")), "-o", str(d / (stem + ".dylib"))], capture_output=True, text=True, timeout=60)
        if not r.returncode:
            return run_oracle("trace", kind, "%x" % va, seed, d / (stem + ".dylib"), timeout=60)
    except subprocess.TimeoutExpired:
        return head + "ERROR took over 60 s to build or trace\n"
    if r.returncode:
        return head + "ERROR compile " + r.stderr[-1500:]


# ------------------------------------------------------------- reporting --

def is_nan32(x):
    return x & 0x7FFFFFFF > 0x7F800000


def is_nan64(x):
    return x & 0x7FFFFFFFFFFFFFFF > 0x7FF0000000000000


def nan_only(diff):
    """Every differing 32-bit lane (or double) is a NaN on both sides."""
    items = re.findall(r" (\S+?)=(\S+)", diff)
    if not items:
        return False
    for name, v in items:
        a, _, b = v.partition("/")
        if name.startswith("XMM"):
            pairs = [(int(x, 16), int(y, 16)) for x, y in zip(a.split("."), b.split("."))]
            wide = all(x == y or is_nan64(p[0] << 32 | x) for p, (x, y) in zip([pairs[0], pairs[0]], pairs[1:2]))
            if not all(x == y or (is_nan32(x) and is_nan32(y)) for x, y in pairs) and not wide:
                return False
        elif name.startswith("ST"):
            if not (is_nan64(int(a, 16)) and is_nan64(int(b, 16))):
                return False
        elif name.startswith("mem@"):
            x, y = int(a, 16), int(b, 16)
            if not ((is_nan32(x) and is_nan32(y)) or ((x | 0x80000) & 0x7FF80000 == 0x7FF80000 and (y | 0x80000) & 0x7FF80000 == 0x7FF80000)):
                return False
        else:
            return False
    return True


def sweep(fns, blocks, args):
    code = {v for v, in index_db().execute("select va from insn")}
    real = lambda v: v in code or v >= build.LUA_BASE
    starts = [("f", v) for v in sorted(fns) if real(v)] + [("b", v) for v in sorted(blocks) if real(v)]
    print("sweep    %d lifted entries are jump-table bytes, not code, and are left out" % sum(not real(v) for v in fns), flush=True)
    if args.kind:
        starts = [s for s in starts if s[0] == args.kind]
    if args.only:
        lo, hi = (int(x, 16) for x in args.only.split("-"))
        starts = [s for s in starts if lo <= s[1] < hi]
    if args.quick:
        starts = starts[::6]
    t0 = time.time()
    lines, cov, compared = [], {}, set()
    # the third pass gives starts that compared nothing so far other data to run on
    for phase, kind, seed, seeds in ((0, "f", args.seed, args.seeds), (1, "b", args.seed, max(1, args.seeds // 2)),
                                     (2, "f", args.seed + 1000, args.seeds * 4)):
        todo = [s for s in starts if s[0] == kind and s not in compared]
        if not todo or time.time() > t0 + args.minutes * 60:
            continue
        p = GEN / ("starts_%d.txt" % phase)
        p.write_text("".join("%s %x\n" % s for s in todo))
        running = [subprocess.Popen([str(EXE), str(GEN), "sweep", str(p), str(i), str(args.jobs), str(seed), str(seeds),
                                     str(OUT / ("r%d_%d.txt" % (phase, i))), str(OUT / ("c%d_%d.txt" % (phase, i)))], start_new_session=True)
                   for i in range(args.jobs)]
        end = t0 + args.minutes * 60
        try:
            for i, r in enumerate(running):
                if r.wait(timeout=max(1, end - time.time())):
                    sys.exit("oracle worker %d failed with status %d" % (i, r.returncode))
        except subprocess.TimeoutExpired:
            print("sweep    stopped at the limit of %g minutes; the rest was not run" % args.minutes, flush=True)
        finally:
            for r in running:                                      # each leads its own group: supervisor and child
                try:
                    os.killpg(r.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                r.wait()
        for i in range(args.jobs):
            new = (OUT / ("r%d_%d.txt" % (phase, i))).read_text().splitlines()
            compared |= {(l[2], int(l[4:12], 16)) for l in new if l[0] in "ODC"}
            lines += new
            c = OUT / ("c%d_%d.txt" % (phase, i))
            for l in c.read_text().splitlines() if c.exists() and c.stat().st_mtime >= t0 else ():
                a, n = l.split()
                cov[int(a, 16)] = max(cov.get(int(a, 16), 0), int(n))
    return starts, lines, cov, time.time() - t0


REPLACED = getattr(build, "REPLACED", {})


def replaced_cause(va, diff):
    """The build swaps two x87-to-integer CRT helpers for C, which skips the
    stack scratch and the volatile registers of the original."""
    items = re.findall(r" (\w+?)(?:@(\w+)|#\d+)?=(\S+)", diff)
    if any(v == "80000000/7fffffff" for _, _, v in items):
        return "Unicorn's fisttp gives 7fffffff out of range (native has the SDM's 80000000)"
    names = {n for n, at, _ in items if not (n == "mem" and at.startswith("01"))}      # a trap keeps no ESP: all stack
    return "hand-written %s: %s" % (REPLACED[va], "only dead stack and volatile registers" if names <= {"dead", "ECX", "EDX", "import"}
                                    else "REAL DIFFERENCE")


def picks_first_nan(rep):
    """The SDM (vol. 1, table 4-7): an SSE operation on two NaNs returns the first
    operand, quieted. QEMU applies the x87 rule instead. True when the native
    result is exactly that and the x86 register held a NaN before."""
    m = re.search(r"^DIVERGE .* what=XMM(\d)", rep, re.M)
    lines = [re.search(r" X%s=(\w+)\.(\w+)" % m[1], l) for l in rep.splitlines() if l.startswith("  ")] if m else []
    if len(lines) < 3 or not all(lines[-3:]):
        return False
    before, x86, nat = (int(l[1] + l[2], 16) for l in lines[-3:])
    for bits, quiet, nan in ((32, 1 << 22, is_nan32), (64, 1 << 51, is_nan64)):
        lanes = [tuple(v >> k & (1 << bits) - 1 for v in (before, x86, nat)) for k in range(0, 128, bits)]
        if all(x == n or (nan(b) and nan(x) and n == b | quiet) for b, x, n in lanes):
            return True
    return False


def recorded(fns, blocks):
    """The last sweep's results, complete or not."""
    lines, cov, starts = [], {}, set()
    first = (GEN / "starts_0.txt").stat().st_mtime
    for f in sorted(OUT.glob("r[012]_*.txt")):
        if f.stat().st_mtime < first:
            continue
        whole = f.read_text()
        new = whole[:whole.rfind("\n") + 1].splitlines()
        lines += new
        starts |= {(l[2], int(l[4:12], 16)) for l in new if l[0] in "ODSUHC"}
        c = f.with_name("c" + f.name[1:])
        if c.exists() and c.stat().st_mtime >= f.stat().st_mtime:
            for l in c.read_text().splitlines():
                a, n = l.split()
                cov[int(a, 16)] = max(cov.get(int(a, 16), 0), int(n))
    # judge what was excused or differed again, with the oracle as it is now
    again = [l for l in lines if l[0] in "HD"]
    f = GEN / "judge.txt"
    f.write_text("".join(" ".join(l.split()[1:4]) + "\n" for l in again))
    new = [l for l in run_oracle("judge", f, timeout=600).splitlines() if l[:2] in ("O ", "S ", "H ", "D ")]
    if len(new) != len(again):
        sys.exit("judged %d of %d cases" % (len(new), len(again)))
    was = collections.Counter(a[0] + b[0] for a, b in zip(again, new))
    print("judged   %d excused or differing cases again: %s" % (len(new), ", ".join("%s->%s %d" % (k[0], k[1], n) for k, n in sorted(was.items()))))
    lines = [l for l in lines if l[0] not in "HD"] + [
        "O %s %s 0 exit" % tuple(l.split()[1:3]) if l[0] == "O" else "S %s %s fault 0" % tuple(l.split()[1:3]) if l[0] == "S" else l for l in new]
    return sorted(starts), lines, cov, 0


def cause_of(start, report, diff, code):
    """-> (class, culprit VA)"""
    i = code.at(start)
    into = int(i.op_str, 16) if i and i.mnemonic == "jmp" and i.op_str.startswith("0x") else start
    if into in REPLACED:
        return replaced_cause(into, diff), into
    if "SMASHED" in report:
        return "harness: the case overwrote a return address on its own stack", 0
    off = re.search(r"^SAID recomp: fell off the end at 0x(\w+)", report, re.M)
    if off:
        va = int(off[1], 16)
        if is_table(va):
            return "harness: the start follows a call that never returns, and what comes next is jump-table data", va
        return "the lifted function ends where x86 goes on", va
    m = re.search(r"^DIVERGE step=\d+ at=(\w+) culprit=(\w+) what=(\S+)", report, re.M)
    if not m:
        if "AGREE" in report:
            return "only the optimised build differs", 0
        m2 = re.search(r"^(FINAL|NATIVE|ERROR|EXIT|DIVERGE).*", report, re.M)
        return "no lockstep divergence: " + (re.sub(r"[0-9a-f]{8}", "#", m2[0])[:70] if m2 else "no report"), 0
    va = int(m[2], 16)
    if va in REPLACED:
        return replaced_cause(va, diff), va
    if code.at(va) and code.at(va).mnemonic == "fld":
        n = re.search(r"^  nat .* ST0=(\w+)", report, re.M)
        x = [int(v, 16) for v in re.findall(r"^  x86 .* ST0=(\w+)", report, re.M)[-1:]]
        if n and x and is_nan64(x[0]) and int(n[1], 16) == x[0] | 1 << 51:
            return "Unicorn's fld leaves a signalling NaN signalling (native quiets it, as the SDM says)", va
    if picks_first_nan(report):
        return "Unicorn picks the wrong one of two NaN operands (native has the SDM's)", va
    what = re.sub(r"@.*", "", m[3]) if m[3].startswith("mem") else re.sub(r"\d", "", m[3]) if m[3][:3] in ("XMM", "ST0", "ST1") else \
        "path" if m[3] == "path" else "register"
    if what in ("XMM", "ST", "mem") and nan_only(diff):
        what += ", NaN bits"
    i = code.at(va) if IMG_LO <= va < IMG_HI else None
    return "%s -> %s" % (i.mnemonic if i else "start", what), va


def report(fns, blocks, starts, lines, cov, secs, args):
    index = index_db()
    code = Code()
    owner = lambda k, v: v if k == "f" else blocks[v]
    ok, diff, skip, crash, deep = collections.Counter(), {}, collections.defaultdict(collections.Counter), [], set()
    ends, wild, smashed = collections.Counter(), collections.Counter(), 0
    for l in lines:
        t = l.split(" ", 4)
        if t[0] == "X":
            deep.add(int(t[1], 16))
            continue
        k, v = t[1], int(t[2], 16)
        if t[0] == "O":
            ok[k, v] += 1
            ends[t[4]] += 1
        elif t[0] == "S":
            skip[k, v][t[3]] += 1
        elif t[0] == "D":
            diff.setdefault((k, v), []).append((int(t[3]), " " + t[4]))
        elif t[0] == "U":
            wild[int(l.split()[4], 16)] += 1
        elif t[0] == "H":
            smashed += 1
        elif t[0] == "C":
            crash.append((k, v, int(t[3]), t[4]))
    tried = {owner(*s) for s in starts}
    good, bad = {owner(*s) for s in ok}, {owner(*s) for s in diff} | {owner(k, v) for k, v, _, _ in crash}
    never = tried - good - bad                          # tried counts owners: a block stands for its function
    ncmp = sum(ok.values()) + sum(map(len, diff.values()))
    print("\nsweep    %d starts in %.0f s" % (len(starts), secs))
    print("  functions tried                 %7d" % len(tried))
    print("  cases compared                  %7d   (%s)" % (ncmp, ", ".join("%d ended at %s" % (n, e) for e, n in ends.most_common())))
    print("  functions fully matching        %7d" % len(good - bad))
    print("  functions with a mismatch       %7d   (%d cases)" % (len(bad), ncmp - sum(ok.values())))
    print("  functions never compared        %7d" % len(never))
    skipped = collections.Counter()
    for c in skip.values():
        skipped.update(c)
    print("  cases not comparable            %7d   (%s)" % (sum(skipped.values()), ", ".join("%s %d" % x for x in skipped.most_common())))
    why = collections.Counter()
    for f in never:
        c = collections.Counter()
        for s in [("f", f)]:
            c.update(skip.get(s, {}))
        why[c.most_common(1)[0][0] if c else "no case ran"] += 1
    print("  return address overwritten      %7d   (the made-up data did it, on x86 too)" % smashed)
    insn = lambda v: index.execute("select 1 from insn where va=?", (v,)).fetchone()
    lost = sorted(v for v in wild if insn(v))
    print("  calls through made-up pointers  %7d   to %d addresses inside .text that are no lifted entry%s"
          % (sum(wild.values()), len(wild), "; at an instruction: " + ", ".join("%08x" % v for v in lost) if lost else ""))
    names = {"budget": "does not finish on made-up data within the block budget", "trap": "executes int3/ud2/int 29h or a privileged instruction",
             "divide-error": "x86 raises a divide error", "pages": "touches more pages than a case may", "fault": "x86 faults: writes to code or constants"}
    for r, n in why.most_common():
        print("      %6d  %s" % (n, names.get(r, r)))

    # how much of the machine code took part in a case that matched
    seen = collections.Counter()
    done = set()
    for a, n in cov.items():
        for va, mn in code.block(a, n):
            if va not in done:
                done.add(va)
                seen[mn] += 1
    total = collections.Counter(dict(index.execute("select mn, count(*) from insn where mn not in ('int3', 'nop') group by mn")))
    game = sum(1 for v in done if v < build.LUA_BASE)
    print("  instructions executed and matched %d of %d in the game (%.0f%%), %d in the Lua DLL"
          % (game, sum(total.values()), 100.0 * game / sum(total.values()), len(done) - game))
    missing = [(m, n) for m, n in total.most_common() if not seen[m]]
    print("  mnemonics never reached: %s" % (", ".join("%s(%d)" % x for x in missing) or "none"))
    (OUT / "coverage.json").write_text(json.dumps({"matched": seen, "total": total}, indent=0))
    if deep:
        print("  float-returning imports called with x87 values live, from: %s" % ", ".join("%08x" % d for d in sorted(deep)[:20]))

    # triage: one lockstep trace per start that differs
    todo = sorted(diff.items(), key=lambda t: (t[0][0] == "b", t[0][1]))
    groups = collections.defaultdict(list)
    if todo and args.triage:
        pick = todo[:args.triage]
        with ThreadPoolExecutor(args.jobs) as pool:
            reps = pool.map(lambda t: trace(fns, blocks, t[0][0], t[0][1], t[1][0][0]), pick)
            for ((k, v), ds), rep in zip(pick, reps):
                c, va = cause_of(v, rep, ds[0][1], code)
                groups[c].append((va, k, v, ds[0][0], ds[0][1]))
        if len(todo) > len(pick):
            print("  (%d of the %d differing starts traced; --triage raises that)" % (len(pick), len(todo)))
    print("\nmismatches by cause (first differing instruction, in lockstep)")
    if not todo:
        print("  none")
    for c, items in sorted(groups.items(), key=lambda t: -len(t[1])):
        vas = collections.Counter(i[0] for i in items)
        print("  %5d starts  %s" % (len(items), c))
        for va, n in vas.most_common(args.show):
            _, k, v, seed, d = next(i for i in items if i[0] == va)
            print("       %08x %-40s x%-4d case %s %08x %d %s" % (va, code.text(va) if va else "", n, k, v, seed, d[:150]))
    for k, v, seed, how in crash:
        print("  CRASH %s %08x %d %s" % (k, v, seed, how))
    (OUT / "mismatches.json").write_text(json.dumps({c: [(hex(a), k, hex(v), s, d) for a, k, v, s, d in i] for c, i in groups.items()}, indent=1))
    return len(bad)


def mutate(code, va):
    """-> (offset, byte) turning the instruction at va into a near relative, or None"""
    b = code.img[va - IMG_LO:va - IMG_LO + 16]
    if b[0] in (0xF2, 0xF3) and b[1] == 0x0F and b[2] in (0x58, 0x59, 0x5C, 0x5D, 0x5E, 0x5F):
        return 2, {0x58: 0x5C, 0x5C: 0x58, 0x59: 0x5E, 0x5E: 0x59, 0x5D: 0x5F, 0x5F: 0x5D}[b[2]]
    if b[0] in (0x01, 0x03, 0x29, 0x2B, 0x23, 0x0B, 0x33):
        return 0, {0x01: 0x29, 0x03: 0x2B, 0x29: 0x01, 0x2B: 0x03, 0x23: 0x0B, 0x0B: 0x23, 0x33: 0x03}[b[0]]
    if b[0] in (0x81, 0x83) and b[1] >> 3 & 7 in (0, 5) and b[1] & 7 != 4:
        return 1, b[1] ^ 0x28
    if b[0] == 0xC1 and b[1] >> 3 & 7 in (4, 5, 7):
        return 1, b[1] & 0xC7 | {4: 5, 5: 4, 7: 5}[b[1] >> 3 & 7] << 3
    if b[0] & 0xF0 == 0x70:
        return 0, b[0] ^ 1
    if b[0] == 0x0F and b[1] & 0xF0 == 0x80:
        return 1, b[1] ^ 1
    return None


def mutants(fns, args, n=300):
    """Test the test: change one executed x86 instruction and expect a mismatch."""
    import random
    rng, code = random.Random(args.seed), Code()
    ok = sorted({int(l[4:12], 16) for i in range(args.jobs) for l in (OUT / ("r0_%d.txt" % i)).read_text().splitlines() if l[0] == "O"})
    picks = [(k, rng.choice(ok)) for k in range(n)]

    def one(t):
        k, va = t
        seen = sorted({int(l[2:], 16) for l in run_oracle("trace", "f", "%x" % va, args.seed).splitlines() if l.startswith("V ")})
        at = [(v, m) for v in seen if (m := mutate(code, v))]
        if not at:
            return None
        v, (off, byte) = random.Random(k).choice(at)
        f, out = WORK / ("mut%d.txt" % k), WORK / ("mut%d.out" % k)
        f.write_text("f %x\n" % va)
        subprocess.run([str(EXE), str(GEN), "sweep", str(f), "0", "1", str(args.seed), "8", str(out), str(out) + ".cov"],
                       env=dict(os.environ, ORACLE_PATCH="%x:%x" % (v + off, byte)))
        hit = any(l[0] in "DC" for l in out.read_text().splitlines())
        return hit, va, v, off, byte
    with ThreadPoolExecutor(args.jobs) as pool:
        res = [r for r in pool.map(one, picks) if r]
    print("mutants  %d wrong x86 instructions, %d noticed" % (len(res), sum(r[0] for r in res)))
    for r in res:
        if not r[0]:
            print("  missed: sub_%08x with byte %08x=%02x   %s" % (r[1], r[2] + r[3], r[4], code.text(r[2])))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("goal", nargs="*", default=["all"])
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--seeds", type=int, default=8, help="seeds per function entry; re-entry points get half (default 8)")
    ap.add_argument("--seed", type=int, default=0, help="the first seed")
    ap.add_argument("--jobs", type=int, default=JOBS)
    ap.add_argument("--kind", choices=["f", "b"], help="only function entries, or only re-entry points")
    ap.add_argument("--minutes", type=float, default=30, help="stop the sweep after this long and report what it has")
    ap.add_argument("--only", help="LO-HI: only starts in this hex address range")
    ap.add_argument("--triage", type=int, default=400, help="how many differing starts to trace")
    ap.add_argument("--show", type=int, default=6, help="example addresses per cause")
    ap.add_argument("--no-build", action="store_true", help="use the oracle as last linked")
    args = ap.parse_args()
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    goal = args.goal[0]
    if goal in ("case", "trace", "lua", "mutants", "report") or args.no_build:
        fns, blocks = index_source()
    else:
        fns, blocks = do_build()
    if goal == "build":
        return 0
    if goal in ("case", "trace"):
        kind, va, seed = args.goal[1], int(args.goal[2], 16), int(args.goal[3])
        if goal == "case":
            print(run_oracle("case", kind, "%x" % va, seed), end="")
            return 0
        rep, code = trace(fns, blocks, kind, va, seed), Code()
        for l in rep.splitlines():
            m = re.match(r"  (?:x86|nat) va=(\w{8})", l)
            print(l + ("    ; " + code.text(int(m[1], 16)) if m else ""))
        return 0
    if goal == "mutants":
        return mutants(fns, args)
    bad = 0
    if goal == "report":
        return 1 if report(fns, blocks, *recorded(fns, blocks), args) else 0
    if goal == "all":
        bad = report(fns, blocks, *sweep(fns, blocks, args), args)
    if goal == "lua" or (goal == "all" and not args.quick):
        out = run_oracle("lua", timeout=1800)
        print("\n" + out, end="")
        bad += "differing-calls=0" not in out
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
