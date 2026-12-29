#!/usr/bin/env python3
"""Fetch and build the tools and libraries build.py needs, into .scratch/tc.

    python3 scripts/recomp/macos/setup_toolchain.py [--prefix DIR] [--jobs N]

    jdk-21*/                 Eclipse Temurin 21, which runs Ghidra
    ghidra_*_PUBLIC/         Ghidra, with its decompiler compiled for arm64
    eos/                     Epic Online Services: dylib, and the older headers
                             that match the game's ABI
    steam/                   Steamworks: dylib and headers
    openal/                  openal-soft, compiled here
    venv/                    Python with pypcode, capstone, pefile and unicorn

Everything downloaded is checked against a SHA-256 written below before it is
used. A part that is present and right is left alone. A part appears under its
final name only when it is complete, so an interrupted run can be repeated: it
continues where it stopped, in the middle of a download too.

Licences: you download these files yourself, from their publishers or from
public repositories that carry them, and their own licences apply to you. The
Steamworks and EOS SDKs in particular are not free software. This repository
contains none of these files and never redistributes them.

Needs an Apple silicon Mac, Apple's command line tools, CMake and Ninja. Uses only
the standard library, and runs on the python3 that comes with those tools.
"""
from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]

JDK_DIR = "jdk-21.0.13.1+2"
JDK_URL = ("https://github.com/adoptium/temurin21-binaries/releases/download/jdk-21.0.13.1%2B2/"
           "OpenJDK21U-jdk_aarch64_mac_hotspot_21.0.13.1_2.tar.gz")
JDK_SHA256 = "48067f2b7c958ed104a9d8a5749be7d25220b0a356b4d2d1bcfaab3e16ad0b14"

GHIDRA_DIR = "ghidra_12.1.4_PUBLIC"
GHIDRA_URL = ("https://github.com/NationalSecurityAgency/ghidra/releases/download/"
              "Ghidra_12.1.4_build/ghidra_12.1.4_PUBLIC_20260921.zip")
GHIDRA_SHA256 = "ddac49f903da9d5bac833e5cc79395098b9c33cfd3279be5f31bd00387d2d4db"

# The dylib is newer than the headers on purpose: the headers are the game's
# version, 1.18.1.2, and the SDK keeps old structure versions working.
EOS_REPO = "https://github.com/EOS-Contrib/eos_plugin_for_unity"
EOS_DYLIB = "libEOSSDK-Mac-Shipping.dylib"          # 1.19.0.3, in Git LFS at tag v6.0.0
EOS_DYLIB_SHA256 = "11d8011bb89bc3a78ad90f3e78f42598a321e4ec97777931aa245022560759e4"
EOS_DYLIB_SIZE = 48574304
EOS_TEAM = "96DBZ92D3Y"
EOS_HEADERS_COMMIT = "82cffe7ca5beff6a5e4155b1d8a2f9784f5e3ec0"     # tag v5.1.3
EOS_HEADERS_PATH = "lib/NativeCode/third_party/eos_sdk/include"
EOS_HEADERS_SHA256 = "539788252de7a160d6b2d27ccc267eaab84c9558bc064ba32a324bd8b99f0339"

STEAM_DYLIB = "libsteam_api.dylib"
STEAM_DYLIB_URL = ("https://raw.githubusercontent.com/rlabrecque/Steamworks.NET/"
                   "eb0f4beeb7af1188b475602269b253dd2ec4aaed/"            # tag 2025.161.0
                   "com.rlabrecque.steamworks.net/Plugins/steam_api.bundle/Contents/MacOS/libsteam_api.dylib")
STEAM_DYLIB_SHA256 = "b2260d2b2ff6ac8d2d10770047967ceb18022fc5c27f94e3246bd7d2a1da82c0"
STEAM_TEAM = "MXGJJ98X76"
STEAM_HEADERS_REPO = "https://github.com/Flourish-Productions/Midnight-Express"
STEAM_HEADERS_COMMIT = "51970c90454f78fee1fc4443ca5aa30f49b24970"
STEAM_HEADERS_PATH = "Plugins/steamworks_sdk_161/sdk/public/steam"
STEAM_HEADERS_SHA256 = "364d37dbb0819385134b8ad5ac78707cd9514281b04f22a7c021ed6a69ebc653"

OPENAL_DIR = "openal-soft-1.25.2"
OPENAL_URL = "https://github.com/kcat/openal-soft/archive/refs/tags/1.25.2.tar.gz"
OPENAL_SHA256 = "fb27e5839aa11f0e5b9d33756965291fad5d6909ab928ea1f796f4a1a6877894"
# Apple clang 21 rejects coreaudio.cpp with this warning as an error.
OPENAL_PATCH = ("-Werror=function-effects", "-Wno-function-effects")
# Ninja, not make: make links the objects in another order, which gives a
# different file from the one that was tested.
OPENAL_OPTIONS = [
    "-GNinja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_OSX_ARCHITECTURES=arm64",
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=13.3", "-DCMAKE_INSTALL_NAME_DIR=@rpath",
    "-DALSOFT_UTILS=OFF", "-DALSOFT_EXAMPLES=OFF",
    "-DALSOFT_REQUIRE_COREAUDIO=ON", "-DALSOFT_BACKEND_WAVE=OFF",
    # whatever Homebrew has installed must not change the result
    "-DALSOFT_BACKEND_PIPEWIRE=OFF", "-DALSOFT_BACKEND_PULSEAUDIO=OFF", "-DALSOFT_BACKEND_JACK=OFF",
    "-DALSOFT_BACKEND_PORTAUDIO=OFF", "-DALSOFT_BACKEND_ALSA=OFF", "-DALSOFT_BACKEND_OSS=OFF",
    "-DALSOFT_BACKEND_OPENSL=OFF",
]

PACKAGES = {"pypcode": "3.3.3", "capstone": "5.0.9", "pefile": "2024.8.26", "unicorn": "2.1.4"}
PACKAGE_SHA256 = {
    "pypcode": ["8df381c579d78c92d3ca6ddbb80def3b81befc7919cb0ca0c75e0dce2de09d5c",     # cp311
                "a60bbe863456f42a97b5b33d10ccb97ae2f725542d1fd871b9293000619532af",     # cp312
                "245e36beb6487c9f4aed1fe20b6c40454d93f52d2f9e56ece79c66c569a50020"],    # cp313
    "capstone": ["fc269c5082e17d7f9f265cd6980e2fdc6ab572df913951d76db0357e06b8001d"],
    "pefile": ["76f8b485dcd3b1bb8166f1128d395fa3d87af26360c2358fb75b80019b957c6f"],
    "unicorn": ["d6c93e0f60328d8f4a1792af3f834137a28050fcc2305f2ec01efe8558a9844e"],
}
# Exits 0 in an arm64 Python that build.py can use, with every package importable.
VENV_CHECK = """
import platform, sys
from importlib import import_module, metadata
assert platform.machine() == "arm64" and (3, 11) <= sys.version_info[:2] <= (3, 13)
for name, version in %r.items():
    import_module(name)
    assert metadata.version(name) == version
""" % PACKAGES


class SetupError(Exception):
    pass


def say(msg):
    print("%-8s %s" % ("setup", msg), flush=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def tree_sha256(top):
    """One hash for a directory: every file's name and content."""
    top, h = Path(top), hashlib.sha256()
    names = (p.relative_to(top).as_posix() for p in top.rglob("*") if p.is_file() and p.name != ".DS_Store")
    for name in sorted(names):
        h.update(("%s  %s\n" % (sha256(top / name), name)).encode())
    return h.hexdigest()


def is_file(path, want):
    return path.is_file() and sha256(path) == want


def run(cmd, **kw):
    cmd = [str(c) for c in cmd]
    r = subprocess.run(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, errors="replace", **kw)
    if r.returncode:
        raise SetupError("this command failed with status %d:\n  %s\n%s" % (
            r.returncode, " ".join(shlex.quote(c) for c in cmd), r.stdout[-4000:].rstrip()))
    return r.stdout


def remove(path):
    if path.is_dir() and not path.is_symlink():
        shutil.rmtree(path)
    elif path.is_symlink() or path.exists():
        path.unlink()


def check_team(path, team):
    """The file is signed, unchanged since, by this Apple developer team."""
    run(["codesign", "--verify", "--strict",
         '-R=anchor apple generic and certificate leaf[subject.OU] = "%s"' % team, path])


class Setup:
    def __init__(self, prefix, jobs):
        self.prefix, self.jobs = Path(prefix), jobs
        self.downloads = self.prefix / "downloads"
        self.partial = self.prefix / ".partial"

    # ---------------------------------------------------------------- helpers

    def stage(self, name):
        """An empty directory on the same volume, to build a part in."""
        d = self.partial / name
        remove(d)
        d.mkdir(parents=True)
        return d

    def publish(self, src, dest):
        """Give a finished file or directory its final name."""
        dest.parent.mkdir(parents=True, exist_ok=True)
        if dest.is_dir() and not dest.is_symlink():     # rename() replaces files, not directories
            old = self.partial / "old"
            remove(old)
            old.parent.mkdir(parents=True, exist_ok=True)
            dest.rename(old)
            src.rename(dest)
            remove(old)
        else:
            if dest.is_symlink():
                dest.unlink()
            src.rename(dest)

    def download(self, url, want, name, headers=()):
        """The file at `url`, verified. curl, for the system's certificates and proxies."""
        out, part = self.downloads / name, self.downloads / (name + ".part")
        if is_file(out, want):
            return out
        remove(out)
        self.downloads.mkdir(parents=True, exist_ok=True)
        say("downloading %s" % name)
        # Not --retry: with it, Apple's curl 8.14.1 exits 0 after a failure.
        cmd = ["/usr/bin/curl", "-fL", "--connect-timeout", "30", "--speed-limit", "1", "--speed-time", "60",
               "-C", "-", "-o", str(part)]
        cmd += ["--progress-bar"] if sys.stderr.isatty() else ["-sS"]
        for h in headers:
            cmd += ["-H", h]
        retries = 2
        while True:
            resumed = part.exists()
            if resumed and sha256(part) == want:
                break
            status = subprocess.run(cmd + [url], stdin=subprocess.DEVNULL).returncode
            if status == 0 and is_file(part, want):
                break
            # 22, 33, 36: the server or the file cannot continue from what is there
            if resumed and status in (0, 22, 33, 36):
                remove(part)
                continue
            if status and status != 22 and retries:
                retries -= 1
                time.sleep(2)
                continue
            if status:
                raise SetupError("could not download %s (curl status %d).\n"
                                 "Check the connection and run this again; it continues where it stopped."
                                 % (url, status))
            got = sha256(part) if part.exists() else "nothing"
            remove(part)
            raise SetupError("%s is not the expected file, and was deleted.\n  expected SHA-256 %s\n"
                             "  received         %s" % (url, want, got))
        part.replace(out)
        return out

    def git_directory(self, repo, commit, path, name):
        """One directory of a public repository at a commit, without the rest of it."""
        say("fetching %s headers" % name)
        d = self.stage(name)
        git = ["git", "-C", d, "-c", "core.autocrlf=false", "-c", "core.hooksPath=/dev/null"]
        env = dict(os.environ, GIT_TERMINAL_PROMPT="0")
        run(["git", "init", "-q", d], env=env)
        for key, value in (("url", repo), ("promisor", "true"), ("partialclonefilter", "tree:0")):
            run(git + ["config", "remote.origin." + key, value], env=env)
        fetch = git + ["fetch", "-q", "--no-tags", "--depth", "1", "--filter=tree:0", "origin"]
        run(fetch + [commit], env=env)
        # all files in one request; checkout alone would make one for each
        listing = run(git + ["ls-tree", "-r", commit, "--", path], env=env)
        run(fetch + [line.split()[2] for line in listing.splitlines()], env=env)
        run(git + ["checkout", "-q", commit, "--", path], env=env)
        return d / path

    def headers(self, src, want, dest):
        got = tree_sha256(src)
        if got != want:
            raise SetupError("the headers for %s are not the expected ones: SHA-256 %s, expected %s"
                             % (dest, got, want))
        self.publish(src, dest)

    # ------------------------------------------------------------------ parts

    def jdk(self):
        dest = self.prefix / JDK_DIR
        if (dest / "Contents" / "Home" / "bin" / "java").exists():
            return False
        archive = self.download(JDK_URL, JDK_SHA256, "jdk.tar.gz")
        d = self.stage("jdk")
        run(["/usr/bin/tar", "-xf", archive, "-C", d])
        run([d / JDK_DIR / "Contents" / "Home" / "bin" / "java", "-version"])
        self.publish(d / JDK_DIR, dest)
        archive.unlink()
        return True

    def ghidra(self):
        dest = self.prefix / GHIDRA_DIR
        if (dest / "support" / "analyzeHeadless").exists():
            return False
        archive = self.download(GHIDRA_URL, GHIDRA_SHA256, "ghidra.zip")
        d = self.stage("ghidra")
        run(["/usr/bin/tar", "-xf", archive, "-C", d])
        self.publish(d / GHIDRA_DIR, dest)
        archive.unlink()
        return True

    def decompiler(self):
        """Ghidra ships this program for Linux and Windows only."""
        feature = self.prefix / GHIDRA_DIR / "Ghidra" / "Features" / "Decompiler"
        dest = feature / "os" / "mac_arm_64" / "decompile"
        if os.access(dest, os.X_OK):
            return False
        say("compiling Ghidra's decompiler")
        src = self.stage("decompiler") / "cpp"
        shutil.copytree(feature / "src" / "decompile" / "cpp", src)
        # The makefile would build for x86_64 on any Mac.
        run(["make", "-C", src, "-j%d" % self.jobs, "ghidra_opt", "CXX=clang++", "ARCH_TYPE=-arch arm64",
             "ADDITIONAL_FLAGS=-Wno-everything"])
        self.publish(src / "ghidra_opt", dest)
        return True

    def eos_library(self):
        dest = self.prefix / "eos" / EOS_DYLIB
        if is_file(dest, EOS_DYLIB_SHA256):
            return False
        ask = {"operation": "download", "transfers": ["basic"],
               "objects": [{"oid": EOS_DYLIB_SHA256, "size": EOS_DYLIB_SIZE}]}
        reply = run(["/usr/bin/curl", "-fsS", "--connect-timeout", "30",
                     "-H", "Accept: application/vnd.git-lfs+json",
                     "-H", "Content-Type: application/vnd.git-lfs+json",
                     "-d", json.dumps(ask), EOS_REPO + ".git/info/lfs/objects/batch"])
        try:
            link = json.loads(reply)["objects"][0]["actions"]["download"]
        except (ValueError, LookupError):
            raise SetupError("%s did not offer %s:\n%s" % (EOS_REPO, EOS_DYLIB, reply[:1000]))
        f = self.download(link["href"], EOS_DYLIB_SHA256, EOS_DYLIB,
                          ["%s: %s" % kv for kv in link.get("header", {}).items()])
        check_team(f, EOS_TEAM)
        self.publish(f, dest)
        return True

    def eos_headers(self):
        dest = self.prefix / "eos" / "include"
        if dest.is_dir() and tree_sha256(dest) == EOS_HEADERS_SHA256:
            return False
        src = self.git_directory(EOS_REPO, EOS_HEADERS_COMMIT, EOS_HEADERS_PATH, "EOS")
        self.headers(src, EOS_HEADERS_SHA256, dest)
        return True

    def steam_library(self):
        dest = self.prefix / "steam" / STEAM_DYLIB
        if is_file(dest, STEAM_DYLIB_SHA256):
            return False
        f = self.download(STEAM_DYLIB_URL, STEAM_DYLIB_SHA256, STEAM_DYLIB)
        check_team(f, STEAM_TEAM)
        self.publish(f, dest)
        return True

    def steam_headers(self):
        dest, alias = self.prefix / "steam" / "include", self.prefix / "steam" / "steam"
        changed = False
        if not (dest.is_dir() and tree_sha256(dest) == STEAM_HEADERS_SHA256):
            src = self.git_directory(STEAM_HEADERS_REPO, STEAM_HEADERS_COMMIT, STEAM_HEADERS_PATH, "Steam")
            for f in src.iterdir():
                if f.suffix != ".h":
                    remove(f)
            self.headers(src, STEAM_HEADERS_SHA256, dest)
            changed = True
        if not alias.exists():              # the name test_steam.py uses
            remove(alias)
            alias.symlink_to("include")
            changed = True
        return changed

    def openal(self):
        dest = self.prefix / "openal"
        recipe = hashlib.sha256(repr((OPENAL_SHA256, OPENAL_PATCH, OPENAL_OPTIONS)).encode()).hexdigest()
        stamp = dest / ".recipe"
        if (dest / "libopenal.dylib").exists() and stamp.exists() and stamp.read_text() == recipe:
            return False
        archive = self.download(OPENAL_URL, OPENAL_SHA256, "openal-soft.tar.gz")
        d = self.stage("openal")
        run(["/usr/bin/tar", "-xf", archive, "-C", d])
        say("compiling openal-soft")
        src, build, out = d / OPENAL_DIR, d / "build", d / "out"
        lists = src / "CMakeLists.txt"
        text = lists.read_text()
        if OPENAL_PATCH[0] not in text:
            raise SetupError("openal-soft's CMakeLists.txt no longer contains %s" % OPENAL_PATCH[0])
        lists.write_text(text.replace(*OPENAL_PATCH))
        run(["cmake", "-S", src, "-B", build, "-DCMAKE_INSTALL_PREFIX=%s" % dest,
             *OPENAL_OPTIONS])
        run(["cmake", "--build", build, "-j", self.jobs])
        run(["cmake", "--install", build, "--prefix", out])
        (out / "libopenal.dylib").symlink_to("lib/libopenal.1.dylib")
        (out / ".recipe").write_text(recipe)
        self.publish(out, dest)
        archive.unlink()
        return True

    def venv(self):
        dest = self.prefix / "venv"
        python = dest / "bin" / "python"
        if python.exists() and subprocess.run([str(python), "-c", VENV_CHECK], stdout=subprocess.DEVNULL,
                                              stderr=subprocess.DEVNULL).returncode == 0:
            return False
        say("creating the Python environment")
        d = self.stage("venv")
        new = d / "venv"
        req = d / "requirements.txt"
        req.write_text("".join("%s==%s %s\n" % (name, version, " ".join(
            "--hash=sha256:" + h for h in PACKAGE_SHA256[name])) for name, version in PACKAGES.items()))
        pinned = ["--require-hashes", "--only-binary", ":all:", "--no-deps", "-r", req]
        uv = shutil.which("uv")
        if uv:
            run([uv, "venv", "-q", "--no-project", "--relocatable",
                 "--python", "cpython-3.12-macos-aarch64", new])
            run([uv, "pip", "install", "-q", "--python", new / "bin" / "python", *pinned])
        else:
            run([find_python(), "-m", "venv", new])
            run([new / "bin" / "python", "-m", "pip", "install", "-q", "--disable-pip-version-check", *pinned])
            for f in (new / "bin").iterdir():       # these name the directory they were made in
                if f.name.lower().startswith(("activate", "pip")):
                    f.unlink()
        run([new / "bin" / "python", "-c", VENV_CHECK])
        self.publish(new, dest)
        return True

    # -------------------------------------------------------------------- all

    def all(self):
        """Do what is missing; the names of the parts that were."""
        self.prefix.mkdir(parents=True, exist_ok=True)
        with open(self.prefix / ".setup.lock", "w") as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise SetupError("another setup is running in %s" % self.prefix)
            # venv last: build.py takes its presence to mean that setup has finished
            parts = [self.openal, self.steam_library, self.steam_headers, self.eos_library, self.eos_headers,
                     self.jdk, self.ghidra, self.decompiler, self.venv]
            done = []
            for part in parts:
                t0 = time.time()
                if part():
                    done.append(part.__name__)
                    say("%s ready (%.0f s)" % (part.__name__.replace("_", " "), time.time() - t0))
            remove(self.partial)
            remove(self.downloads)
        return done


def find_python():
    """A Python for the environment when there is no uv."""
    for name in ("python3.12", "python3.13", "python3.11"):
        path = shutil.which(name)
        if path and subprocess.run([path, "-c", "import platform, venv, ensurepip; "
                                    "assert platform.machine() == 'arm64'"],
                                   stderr=subprocess.DEVNULL).returncode == 0:
            return path
    raise SetupError("no uv and no arm64 Python 3.11, 3.12 or 3.13 on PATH. Install one of them:\n"
                     "  brew install uv\n  brew install python@3.12")


def check_host():
    if sys.platform != "darwin" or os.uname().machine != "arm64":
        raise SetupError("this needs an Apple silicon Mac, and a python3 that is not running under Rosetta")
    # clang, make and git in /usr/bin are stand-ins until these are installed
    if subprocess.run(["xcode-select", "-p"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        raise SetupError("Apple's command line tools are missing. Install them:\n  xcode-select --install")
    missing = [tool for tool in ("cmake", "ninja") if not shutil.which(tool)]
    if missing:
        raise SetupError("%s missing. Install:\n  brew install %s" % (" and ".join(missing), " ".join(missing)))
    if not shutil.which("uv"):
        find_python()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--prefix", type=Path, default=ROOT / ".scratch" / "tc", help="default: .scratch/tc")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="parallel compile jobs")
    args = ap.parse_args()
    try:
        check_host()
        done = Setup(args.prefix.resolve(), args.jobs).all()
    except SetupError as e:
        sys.exit("setup_toolchain.py: %s" % e)
    except KeyboardInterrupt:
        sys.exit("setup_toolchain.py: stopped; run it again to continue")
    say("the toolchain in %s is %s" % (args.prefix, "complete" if done else "up to date"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
