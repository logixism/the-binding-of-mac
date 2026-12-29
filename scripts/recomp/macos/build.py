#!/usr/bin/env python3
"""Build the native macOS game from your own installed copy.

    python3 scripts/recomp/macos/build.py            everything that is out of date
    python3 scripts/recomp/macos/build.py run        build, then start the game
    python3 scripts/recomp/macos/build.py lift       stop after the C is written
    python3 scripts/recomp/macos/build.py setup      fetch the toolchain only

Stages, each skipped while its inputs are unchanged:

    setup    a private Python, JDK, Ghidra and the EOS library, in .scratch/tc
    input    the game exe and Lua DLL, copied from the Steam installation
    analyze  Ghidra's function inventory of both
    lift     x86 -> C, then the source-level passes in lift_passes()
    compile  clang, one object per translation unit
    link     output/recomp/macos/Isaac.app

The game's files are read from the installation, never written. Nothing
derived from them leaves tools/, output/ and .scratch/, which git ignores.
"""
from __future__ import annotations

import argparse
import concurrent.futures as cf
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
HERE = Path(__file__).resolve().parent
RECOMP = ROOT / "scripts" / "recomp"
HOST = RECOMP / "host"
LIFT = RECOMP / "lift"
TC = ROOT / ".scratch" / "tc"
TOOLS = ROOT / "tools"
OUT = ROOT / "output" / "recomp"
MAC = OUT / "macos"
GEN = MAC / "gen"
SRC = MAC / "src"
OBJ = MAC / "obj"
APP = MAC / "Isaac.app"

GAME_DIR = Path(os.environ.get("ISAAC_GAME_DIR") or Path.home() /
                "Library/Application Support/Steam/steamapps/common/The Binding of Isaac Rebirth")
VERSION = "1.9.7.22"
EXE = TOOLS / ("isaac-ng.v%s.exe" % VERSION)
LUA_DLL = TOOLS / "Lua5.3.3r.rebased.dll"
LUA_BASE = 0xD80000
LUA_SHA256 = "fb84afbc5b227b06f71022bb6c0bcc0a39f85e5939b789489906bc128d05a13e"
ENTRY_RVA = 0x718C24
IMAGE_SIZE = 0x92F000
TIMESTAMP = 1798176981
# The version check: every section the lift reads, by content. The installed
# file also carries Steam's start-up section, which is neither read nor kept.
SECTION_SHA256 = {
    ".text": "26ed3d3fd4a161cc", ".rdata": "9abbd294522c12b7", ".data": "6d04a4ee2e6f4f99",
    ".rsrc": "62b67f367e164957", ".reloc": "3289b52d87fb6638",
}
TEXT_RANGE = "0x401000:0x%x" % (LUA_BASE + 0x2C62E)

# Host sources that only make sense in a browser, or that the native tree replaces.
HOST_SKIP = {
    "host_audio_web.c", "host_fastpath.c", "host_gl_cache.c", "host_gl_clientarrays.c",
    "host_gl_fast.c", "host_gl_lazy.c", "host_gl_webgl.c", "host_img_keep.c", "host_lua.c",
    "host_lua_gcstate.c", "host_preload.c", "host_rgon.c", "host_shims_steam.c",
    "host_snd_lazy.c", "missing_fns.c",
}

CFLAGS = ["-arch", "arm64", "-mmacosx-version-min=13.3", "-O2", "-g1", "-DISAAC_NATIVE=1",
          "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv"]
LIFT_CFLAGS = ["-std=gnu11", "-w", "-DRECOMP_MEM_CHECK=0", "-DRECOMP_CALL_IC=1"]
HOST_CFLAGS = ["-Wall", "-Wno-unused-parameter", "-Wno-unused-function",
               "-Werror=pointer-to-int-cast", "-Werror=int-to-pointer-cast",
               "-Werror=int-to-void-pointer-cast", "-Werror=implicit-function-declaration"]


def say(stage, msg):
    print("%-8s %s" % (stage, msg), flush=True)


def die(msg):
    sys.exit("build.py: " + msg)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def digest(*parts):
    h = hashlib.sha256()
    for p in parts:
        h.update(p if isinstance(p, bytes) else str(p).encode())
        h.update(b"\0")
    return h.hexdigest()


class Stamp:
    """A stage is current while the digest of its inputs is the recorded one."""

    def __init__(self, name, key):
        self.path, self.key = MAC / "stamps" / name, key

    def current(self):
        return self.path.exists() and self.path.read_text() == self.key

    def write(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.path.write_text(self.key)


def sh(cmd, env=None, quiet=False, log=None):
    full = dict(os.environ, **(env or {}))
    r = subprocess.run([str(c) for c in cmd], cwd=ROOT, env=full, text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if log:
        Path(log).write_text(r.stdout)
    if r.returncode:
        print(r.stdout[-6000:])
        die("failed: %s" % " ".join(str(c) for c in cmd[:3]))
    if not quiet:
        for line in r.stdout.strip().splitlines()[-2:]:
            print("         " + line)
    return r.stdout


def py():
    return TC / "venv" / "bin" / "python"


def exe_env(exe):
    return {"ISAAC_EXE": str(exe), "ISAAC_EXE_SHA256": sha(exe),
            "ISAAC_SHIM_GEN_DIR": str(GEN), "ISAAC_LAYOUT_HEADER": str(HERE / "include" / "isaac_native.h")}


# ------------------------------------------------------------------- input --

def stage_input():
    src = GAME_DIR / "isaac-ng.exe"
    if not src.exists():
        die("the game is not installed at %s (set ISAAC_GAME_DIR)" % GAME_DIR)
    TOOLS.mkdir(exist_ok=True)
    data = src.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec, opt_size = struct.unpack_from("<H12xH", data, pe + 6)
    table = pe + 24 + opt_size
    end, kept = 0, 0
    for i in range(nsec):
        o = table + 40 * i
        name = data[o:o + 8].rstrip(b"\0").decode("latin1")
        rsize, raw = struct.unpack_from("<II", data, o + 16)
        if name not in SECTION_SHA256:
            continue
        got = hashlib.sha256(data[raw:raw + rsize]).hexdigest()[:16]
        if got != SECTION_SHA256[name]:
            die("the installed game is not version %s (section %s differs). This tree lifts that version "
                "only; see docs/MACOS.md, \"When the game updates\"." % (VERSION, name))
        if i != kept:
            die("unexpected section order in %s" % src)
        kept, end = kept + 1, max(end, raw + rsize)
    if kept != len(SECTION_SHA256):
        die("%s has %d of the %d sections expected" % (src, kept, len(SECTION_SHA256)))
    out = bytearray(data[:end])
    struct.pack_into("<H", out, pe + 6, kept)
    struct.pack_into("<I", out, pe + 24 + 16, ENTRY_RVA)
    struct.pack_into("<I", out, pe + 24 + 56, IMAGE_SIZE)
    out[table + 40 * kept:table + 40 * nsec] = bytes(40 * (nsec - kept))
    if not EXE.exists():
        EXE.write_bytes(out)
        EXE.chmod(0o444)
        say("input", "game %s -> %s" % (VERSION, EXE.relative_to(ROOT)))
    dll = GAME_DIR / "Lua5.3.3r.dll"
    if sha(dll) != LUA_SHA256:
        die("%s is not the Lua build this tree lifts" % dll)
    if not LUA_DLL.exists():
        sh([py(), HERE / "rebase_dll.py", dll, LUA_DLL, hex(LUA_BASE)], quiet=True)
        say("input", "Lua -> %s" % LUA_DLL.relative_to(ROOT))


# ----------------------------------------------------------------- analyze --

def stage_analyze():
    dotted = [part for part in OUT.parts if part.startswith(".")]
    if dotted:
        die("Ghidra does not accept a path with a folder that starts with a dot (%s). Move this "
            "repository somewhere else." % dotted[0])
    env = {"JAVA_HOME": str(next(TC.glob("jdk-21*")) / "Contents" / "Home"),
           "GHIDRA_HOME": str(next(TC.glob("ghidra_*_PUBLIC")))}
    env["PATH"] = env["JAVA_HOME"] + "/bin:" + os.environ["PATH"]
    for exe, name, out in ((EXE, "ghidra_" + VERSION.replace(".", "_"), OUT / "export"),
                           (LUA_DLL, "ghidra_lua", OUT / "export-lua")):
        inv = out / "functions.raw.jsonl"
        if not inv.exists():
            say("analyze", "%s (Ghidra; the game takes about 15 minutes)" % exe.name)
            sh(["node", RECOMP / "export-all.mjs", "--stage", "analyze,recover,inventory", "--input", exe,
                "--project-dir", OUT / name, "--out", out, "--threads", os.cpu_count() or 4,
                "--heap", "5G", "--analyze-heap", "6G", "--recover-heap", "5G"], env=env)
        e = exe_env(exe)
        index = ROOT / "output" / "decomp" / e["ISAAC_EXE_SHA256"][:12] / "index" / "pe-index.sqlite"
        if not index.exists():
            sh([py(), ROOT / "scripts/decomp/tools/build-pe-index.py"], env=e)
    if not (OUT / "census" / "imports.json").exists():
        sh([py(), RECOMP / "census" / "run_all.py"], env=exe_env(EXE))
    # orphan_starts.py reads the merged inventory's name; the raw one has every field it uses
    merged = OUT / "export" / "functions.jsonl"
    if not merged.exists():
        shutil.copyfile(OUT / "export" / "functions.raw.jsonl", merged)


# -------------------------------------------------------------------- lift --

def lifter_inputs():
    files = sorted(LIFT.glob("*.py")) + sorted(HERE.glob("*.py")) + [HOST / "gen_shims.py", HOST / "stdcall_bytes.tsv",
            HERE / "include" / "isaac_native.h"]
    return [f.read_bytes() for f in files if f.name not in ("build.py", "setup_toolchain.py")]


def stage_lift(jobs):
    stamp = Stamp("lift", digest(sha(EXE), sha(LUA_DLL), *lifter_inputs(), sorted(REPLACED.items()),
                                 (OUT / "export" / "functions.raw.jsonl").stat().st_size))
    if stamp.current():
        return
    t0 = time.time()
    GEN.mkdir(parents=True, exist_ok=True)
    env, lua_env = exe_env(EXE), exe_env(LUA_DLL)
    sh([py(), HOST / "boot_tables.py"], env=env, quiet=True)
    sh([py(), HOST / "gen_shims.py"], env=env, quiet=True)
    table = OUT / "host" / "shim-table.json"
    guessed = [r["symbol"] for r in json.loads(table.read_text())["imports"]
               if r["isStdcall"] and r["argBytesSource"] in ("measured-push-count", "UNKNOWN-PURGE")]
    if guessed:
        die("add the argument bytes of these imports to host/stdcall_bytes.tsv: " + " ".join(guessed))
    sh([py(), HERE / "gen_lua_glue.py", LUA_DLL, table, GEN], quiet=True)
    sh([py(), HERE / "gen_eos.py", EXE, TC / "eos" / "include", GEN], quiet=True)

    game, lua = OUT / "lift" / "game", OUT / "lift" / "lua"
    starts, lua_starts = OUT / "lift" / "starts_union.txt", OUT / "lift" / "lua_starts.txt"
    export, export_lua = OUT / "export", OUT / "export-lua"
    sh([py(), LIFT / "prepare_starts.py", "--exe", EXE, "--functions", export / "functions.raw.jsonl"], env=env, quiet=True)
    sh([py(), LIFT / "orphan_starts.py", "--write"], env=env, quiet=True)
    sh([py(), HERE / "eh_starts.py", EXE, starts], quiet=True)
    sh([py(), HERE / "pointer_starts.py", EXE, starts], quiet=True)
    sh([py(), LIFT / "prepare_starts.py", "--exe", LUA_DLL, "--functions", export_lua / "functions.raw.jsonl",
        "--out", lua_starts], env=lua_env, quiet=True)
    sh([py(), HERE / "pointer_starts.py", LUA_DLL, lua_starts], quiet=True)

    def lift(exe, functions, frags, imports, shims, starts, out, split, env):
        shutil.rmtree(out, ignore_errors=True)
        out.mkdir(parents=True)
        text = sh([py(), LIFT / "lift_parallel.py", "--jobs", jobs, "--exe", exe, "--ghidra-functions", functions,
                   "--fragments-tsv", frags, "--imports", imports, "--shim-table", shims, "--va-file", starts,
                   "--dispatch", "auto", "--follow", "--max-insns", "100000", "--split-va", split, "--trace-va",
                   "--out", out, "--module", "lifted", "--stats", out / "stats.json"], env=env, quiet=True)
        say("lift", "%s: %s" % (exe.name, text.strip().splitlines()[-1].split(": ", 1)[-1]))
        sh([py(), LIFT / "patch_reentry.py", "--dir", out, "--exe", exe], env=env, quiet=True)

    lift(EXE, export / "functions.raw.jsonl", export / "recovered-functions.tsv", OUT / "census" / "imports.json",
         table, starts, game, "0x18000", env)
    lift(LUA_DLL, export_lua / "functions.raw.jsonl", export_lua / "recovered-functions.tsv",
         GEN / "lua-imports.json", GEN / "lua-shim-table.json", lua_starts, lua, "0x8000", lua_env)
    merge(game, lua)
    lift_passes()
    sh([py(), LIFT / "check_lifted.py", "--dir", SRC], quiet=True)
    for exe, files in ((EXE, "lifted_g*.c"), (LUA_DLL, "lifted_l*.c")):
        sh([py(), HERE / "pointer_starts.py", exe, "--lifted", SRC, files], quiet=True)
    sh([py(), LIFT / "mkstubs.py", "--dir", SRC, "--no-import-stubs"], quiet=True)
    sh([py(), LIFT / "mkdispatch.py", "--dir", SRC, "--exe", EXE, "--text", TEXT_RANGE, "--no-hand-written"], quiet=True)
    (GEN / "mac_build.h").write_text(
        "/* GENERATED by build.py */\n#define ISAAC_GAME_VERSION \"%s\"\n#define ISAAC_EXE_TIMESTAMP %du\n"
        "#define ISAAC_LUA_TIMESTAMP %du\n" % (VERSION, TIMESTAMP, struct.unpack_from(
            "<I", LUA_DLL.read_bytes(), struct.unpack_from("<I", LUA_DLL.read_bytes(), 0x3C)[0] + 8)[0]))
    stamp.write()
    say("lift", "done in %.0f s" % (time.time() - t0))


def write_if_changed(path, data):
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def merge(game, lua):
    """One tree of translation units with one declarations header."""
    SRC.mkdir(parents=True, exist_ok=True)
    keep = {"lifted_decls.h", "recomp_state.h", "missing.txt", "call_cont.txt"}
    for d, tag in ((game, "g"), (lua, "l")):
        for f in sorted(d.glob("lifted_*.c")):
            name = "lifted_%s%s" % (tag, f.name[len("lifted_"):])
            (SRC / name).write_bytes(f.read_bytes())
            keep.add(name)
    decls, seen = ["/* generated */", '#include "recomp_state.h"', '#include "recomp_rt.h"', ""], set()
    for d in (game, lua):
        for line in (d / "lifted_decls.h").read_text().splitlines():
            if line.endswith(";") and line not in seen:
                seen.add(line)
                decls.append(line)
    write_if_changed(SRC / "lifted_decls.h", ("\n".join(decls) + "\n").encode())
    write_if_changed(SRC / "recomp_state.h", (game / "recomp_state.h").read_bytes())
    for name in ("missing.txt", "call_cont.txt"):
        write_if_changed(SRC / name, (game / name).read_bytes() + (lua / name).read_bytes())
    for f in SRC.glob("lifted_*.c"):
        if f.name not in keep:
            f.unlink()


def lift_passes():
    """The upstream passes that are not tied to its version's addresses.

    Its address-keyed patches were reviewed one by one and are left out. Most
    speed up the browser, live within its memory, or undo hand edits this exe
    never had. The two that repair a lifter defect (x87 to integer) are fixed
    in the lifter and mac_math.c instead. The three that relax the game's rules
    -- achievements and new saves with mods or the console on -- are left out
    on purpose: here they would reach the player's real Steam account."""
    sys.path.insert(0, str(LIFT))
    from lift_patches import apply_entry_first, apply_mmx64, apply_ret_eip
    import contextlib
    import io
    replace_functions()
    with contextlib.redirect_stdout(io.StringIO()):
        apply_entry_first(SRC)
        apply_mmx64(SRC)
        apply_ret_eip(SRC)


# The CRT's x87 -> integer pair. Its fallback for a CPU without SSE3 takes the
# 80-bit register image apart, and lifted code keeps x87 values as doubles.
REPLACED = {0x00B197D0: "isaac_x87_ftol3_32", 0x00B19850: "isaac_x87_ftol3_64"}


def replace_functions():
    left = dict(REPLACED)
    for f in sorted(SRC.glob("lifted_g*.c")):
        text = f.read_text()
        for va in list(left):
            head = "void sub_%08x(CpuState *restrict s) {\n" % va
            at = text.find(head)
            if at < 0:
                continue
            end = text.index("\n}\n", at) + 3
            text = (text[:at] + "void %s(CpuState *restrict s);   /* mac_math.c */\n" % left[va] + head
                    + "  RECOMP_VA(0x%xu);\n  %s(s);\n}\n" % (va, left.pop(va)) + text[end:])
            f.write_text(text)
    if left:
        die("not in the lifted game: %s" % ", ".join("0x%08x" % v for v in left))


# ----------------------------------------------------------------- compile --

OWN = {"dispatch_tbl.h"}          # generated beside its only user, dispatch_tbl.c


def includes():
    dirs = [HERE / "include", HERE / "compat", HOST / "include", GEN, LIFT, SRC, HERE / "libm"]
    dirs += [TC / "eos" / "include", TC / "steam" / "include"]
    return [a for d in dirs for a in ("-I", str(d))]


def sources():
    """-> [(source, extra flags)]"""
    lifted = [(f, LIFT_CFLAGS) for f in sorted(SRC.glob("lifted_*.c"))]
    lifted += [(SRC / "dispatch_tbl.c", LIFT_CFLAGS), (SRC / "stubs.c", LIFT_CFLAGS),
               (LIFT / "recomp_rt.c", ["-std=gnu11", "-w"])]
    host = [f for f in sorted((HOST / "src").glob("*.c")) if f.name not in HOST_SKIP]
    host += sorted(GEN.glob("*.c")) + sorted((HERE / "src").glob("*.c"))
    out = lifted + [(f, ["-std=gnu11"] + HOST_CFLAGS) for f in host]
    out += [(f, ["-std=gnu11", "-fobjc-arc"] + HOST_CFLAGS) for f in sorted((HERE / "src").glob("*.m"))]
    out += [(f, ["-std=c++17"] + HOST_CFLAGS[:-1]) for f in sorted((HERE / "src").glob("*.cpp"))]
    out += [(f, ["-std=gnu11", "-w", "-fno-builtin"]) for f in sorted((HERE / "libm").glob("**/*.c"))]
    return out


def stage_compile(jobs):
    OBJ.mkdir(parents=True, exist_ok=True)
    inc = includes()
    def headers(*dirs):
        return digest(*[p.read_bytes() for d in dirs for p in sorted(d.glob("**/*.h")) if p.name not in OWN])

    # the lifted files are most of the work, so they depend on nothing they do not include
    lift_h = headers(LIFT, SRC)
    host_h = headers(HERE / "include", HERE / "compat", HOST / "include", GEN, LIFT, SRC, HERE / "libm")
    todo, objs, names = [], [], set()
    for src, flags in sources():
        stem = src.stem + ("" if src.stem not in names else "_" + src.parent.name)
        names.add(stem)
        obj, rec = OBJ / (stem + ".o"), OBJ / (stem + ".key")
        cc = "clang++" if src.suffix == ".cpp" else "clang"
        cmd = [cc, "-c", *CFLAGS, *flags, *inc, str(src), "-o", str(obj)]
        key = digest(lift_h if src.name.startswith("lifted_") else host_h, " ".join(cmd), src.read_bytes())
        objs.append(obj)
        if not (obj.exists() and rec.exists() and rec.read_text() == key):
            todo.append((src, cmd, rec, key))
    for stale in set(OBJ.glob("*.o")) - set(objs):
        stale.unlink()
    if not todo:
        return objs, False
    t0, failed = time.time(), 0

    def one(item):
        src, cmd, rec, key = item
        rec.unlink(missing_ok=True)
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode == 0:
            rec.write_text(key)
        return src, r

    say("compile", "%d of %d files" % (len(todo), len(objs)))
    # the largest first, so one giant file does not run alone at the end
    todo.sort(key=lambda t: -t[0].stat().st_size)
    with cf.ThreadPoolExecutor(jobs) as pool:
        for src, r in pool.map(one, todo):
            if r.stderr.strip() and (r.returncode or src.is_relative_to(RECOMP)):
                print("---- %s\n%s" % (src.relative_to(ROOT), r.stderr.strip()[:3000]))
            failed += r.returncode != 0
    if failed:
        die("%d file(s) did not compile" % failed)
    say("compile", "done in %.0f s" % (time.time() - t0))
    return objs, True


# -------------------------------------------------------------------- link --

FRAMEWORKS = ["Cocoa", "OpenGL", "ImageIO", "GameController", "CoreHaptics", "IOKit", "UniformTypeIdentifiers", "CoreVideo", "Carbon",
              "CoreFoundation", "AudioToolbox", "CoreAudio"]


def bundled_libraries():
    """The dylibs that go inside the app: {name in the bundle: file}."""
    libs = {"libEOSSDK-Mac-Shipping.dylib": TC / "eos" / "libEOSSDK-Mac-Shipping.dylib",
            "libsteam_api.dylib": TC / "steam" / "libsteam_api.dylib",
            "libopenal.1.dylib": TC / "openal" / "lib" / "libopenal.1.dylib"}
    missing = [str(p) for p in libs.values() if not p.exists()]
    if missing:
        die("run the setup stage first; missing: %s" % ", ".join(missing))
    return libs


def stage_link(objs):
    libs = bundled_libraries()
    macos, frameworks = APP / "Contents" / "MacOS", APP / "Contents" / "Frameworks"
    for d in (macos, frameworks, APP / "Contents" / "Resources"):
        d.mkdir(parents=True, exist_ok=True)
    exe = macos / "Isaac"
    for name, f in libs.items():
        shutil.copyfile(f, frameworks / name)
        (frameworks / name).chmod(0o755)
    rsp = MAC / "link.rsp"
    args = ["-arch", "arm64", "-mmacosx-version-min=13.3", "-o", exe, *objs]
    args += [frameworks / n for n in libs if n != "libopenal.1.dylib"]      # that one is loaded at run time
    args += [a for f in FRAMEWORKS for a in ("-framework", f)]
    # the guest's deepest call chains run on this stack, one host frame per guest frame
    args += ["-lcurl", "-lc++", "-Wl,-stack_size,0x20000000",
             "-Wl,-rpath,@executable_path/../Frameworks", "-Wl,-rpath,@executable_path"]
    rsp.write_text("\n".join('"%s"' % a for a in args))
    t0 = time.time()
    r = subprocess.run(["clang", "@%s" % rsp], capture_output=True, text=True)
    if r.returncode:
        print(r.stderr[-8000:])
        die("link failed")
    (APP / "Contents" / "Info.plist").write_text((HERE / "Info.plist").read_text())
    for name in libs:
        for old in (name, "@loader_path/" + name):
            subprocess.run(["install_name_tool", "-change", old, "@rpath/" + name, str(exe)], capture_output=True)
    sh(["codesign", "--force", "--sign", "-", "--entitlements", HERE / "Isaac.entitlements", APP], quiet=True)
    say("link", "%s (%d MB) in %.0f s" % (APP.relative_to(ROOT), exe.stat().st_size >> 20, time.time() - t0))


# ------------------------------------------------------------------- setup --

def stage_setup():
    if subprocess.run([sys.executable, str(HERE / "setup_toolchain.py")]).returncode:
        die("setup failed")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("goal", nargs="?", default="app", choices=["app", "run", "lift", "setup"])
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()
    if sys.platform != "darwin" or os.uname().machine != "arm64":
        die("this builds on Apple silicon Macs only")
    if args.goal == "setup" or not py().exists():
        stage_setup()
        if args.goal == "setup":
            return 0
    if Path(sys.prefix).resolve() != (TC / "venv").resolve():
        os.execv(py(), [str(py()), __file__, *sys.argv[1:]])
    stage_input()
    stage_analyze()
    stage_lift(args.jobs)
    if args.goal == "lift":
        return 0
    objs, changed = stage_compile(args.jobs)
    exe = APP / "Contents" / "MacOS" / "Isaac"
    if changed or not exe.exists() or any(o.stat().st_mtime > exe.stat().st_mtime for o in objs):
        stage_link(objs)
    if args.goal == "run":
        os.execv(exe, [str(exe)])
    return 0


if __name__ == "__main__":
    sys.exit(main())
