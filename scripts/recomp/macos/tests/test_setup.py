#!/usr/bin/env python3
"""Tests for setup_toolchain.py.

    python3 scripts/recomp/macos/tests/test_setup.py           offline, seconds
    python3 scripts/recomp/macos/tests/test_setup.py --full    the real thing: about 900 MB
                                                               of downloads, into .scratch/

--full compares the result with .scratch/tc where that exists, and deletes it.
"""
import functools
import hashlib
import http.server
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import setup_toolchain as st  # noqa: E402

DATA = bytes(range(256)) * 400
WANT = hashlib.sha256(DATA).hexdigest()


class Server(http.server.BaseHTTPRequestHandler):
    """/file is DATA and honours Range; anything else does not exist."""

    def do_GET(self):
        start = int(re.match(r"bytes=(\d+)-", self.headers.get("Range", "bytes=0-"))[1])
        self.server.starts.append(start)
        if self.path != "/file":
            return self.send_error(404)
        if start >= len(DATA):
            return self.send_error(416)
        self.send_response(206 if start else 200)
        if start:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, len(DATA) - 1, len(DATA)))
        self.send_header("Content-Length", str(len(DATA) - start))
        self.end_headers()
        self.wfile.write(DATA[start:])

    def log_message(self, *args):
        pass


class Download(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)
        self.http = http.server.HTTPServer(("127.0.0.1", 0), Server)
        self.http.starts = []
        threading.Thread(target=self.http.serve_forever, daemon=True).start()
        self.addCleanup(self.http.server_close)
        self.addCleanup(self.http.shutdown)
        self.url = "http://127.0.0.1:%d/file" % self.http.server_port
        self.setup = st.Setup(self.dir, 1)
        self.part = self.dir / "downloads" / "f.part"
        self.part.parent.mkdir()
        self.get = functools.partial(self.setup.download, self.url, WANT, "f")

    def test_good_file(self):
        self.assertEqual(self.get().read_bytes(), DATA)
        self.assertFalse(self.part.exists())

    def test_verified_file_is_not_fetched_again(self):
        self.get()
        self.get()
        self.assertEqual(self.http.starts, [0])

    def test_wrong_content_is_rejected_and_deleted(self):
        with self.assertRaisesRegex(st.SetupError, "not the expected file"):
            self.setup.download(self.url, "0" * 64, "f")
        self.assertEqual(list(self.part.parent.iterdir()), [])

    def test_interrupted_download_continues(self):
        self.part.write_bytes(DATA[:1000])
        self.assertEqual(self.get().read_bytes(), DATA)
        self.assertEqual(self.http.starts, [1000])

    def test_corrupt_beginning_is_fetched_again(self):
        self.part.write_bytes(b"x" * 1000)
        self.assertEqual(self.get().read_bytes(), DATA)
        self.assertEqual(self.http.starts, [1000, 0])

    def test_too_long_leftover_is_fetched_again(self):
        self.part.write_bytes(DATA + b"x")
        self.assertEqual(self.get().read_bytes(), DATA)

    def test_corrupt_finished_file_is_fetched_again(self):
        (self.part.parent / "f").write_bytes(b"x")
        self.assertEqual(self.get().read_bytes(), DATA)

    def test_missing_file(self):
        with self.assertRaisesRegex(st.SetupError, "could not download"):
            self.setup.download(self.url + "x", WANT, "f")

    def test_connection_failure_keeps_the_partial_file(self):
        self.part.write_bytes(DATA[:1000])
        with self.assertRaisesRegex(st.SetupError, "continues where it stopped"):
            self.setup.download("http://127.0.0.1:1/file", WANT, "f")
        self.assertEqual(self.part.read_bytes(), DATA[:1000])


class Parts(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir)

    def test_wrong_headers_leave_the_old_ones(self):
        new, old = self.dir / "new", self.dir / "include"
        for d in (new, old):
            d.mkdir()
            (d / "a.h").write_text(d.name)
        with self.assertRaisesRegex(st.SetupError, "not the expected ones"):
            st.Setup(self.dir, 1).headers(new, "0" * 64, old)
        self.assertEqual((old / "a.h").read_text(), "include")

    def test_directory_hash_covers_names_and_content(self):
        f = self.dir / "a.h"
        f.write_text("1")
        first = st.tree_sha256(self.dir)
        f.write_text("2")
        second = st.tree_sha256(self.dir)
        f.rename(self.dir / "b.h")
        self.assertEqual(len({first, second, st.tree_sha256(self.dir)}), 3)

    def test_replacing_a_link_keeps_its_target(self):
        target, new, link = self.dir / "target", self.dir / "new", self.dir / "link"
        target.mkdir()
        (target / "keep").touch()
        new.mkdir()
        link.symlink_to("target")
        st.Setup(self.dir, 1).publish(new, link)
        self.assertFalse(link.is_symlink())
        self.assertTrue((target / "keep").exists())

    def test_signature_of_another_team_is_rejected(self):
        with self.assertRaises(st.SetupError):
            st.check_team("/bin/ls", st.EOS_TEAM)


def full():
    prefix, real = st.ROOT / ".scratch" / "setup-test" / "tc", st.ROOT / ".scratch" / "tc"
    cmd = [sys.executable, str(HERE.parent / "setup_toolchain.py"), "--prefix", str(prefix), "--jobs", "3"]
    st.remove(prefix)
    try:
        for name in ("first", "second"):
            t0 = time.time()
            r = subprocess.run(cmd, stdout=subprocess.PIPE, text=True)
            print(r.stdout, end="")
            if r.returncode or ("up to date" in r.stdout) != (name == "second"):
                sys.exit("%s run: wrong result" % name)
            print("%s run: %.1f s" % (name, time.time() - t0))
        decompiler = st.GHIDRA_DIR + "/Ghidra/Features/Decompiler/os/mac_arm_64/decompile"
        bad = []
        for name in ("eos/" + st.EOS_DYLIB, "eos/include", "steam/" + st.STEAM_DYLIB, "steam/include",
                     st.JDK_DIR, "openal/lib/libopenal.1.dylib", "openal/include", decompiler):
            a, b = prefix / name, real / name
            if not b.exists():
                print("not in .scratch/tc: " + name)
                continue
            f = st.tree_sha256 if a.is_dir() else st.sha256
            same = f(a) == f(b)
            print("%-9s %s" % ("same" if same else "DIFFERENT", name))
            if not same:
                bad.append(name)
        if bad:
            sys.exit("different from .scratch/tc: " + ", ".join(bad))
    finally:
        st.remove(prefix)


if __name__ == "__main__":
    if sys.argv[1:] == ["--full"]:
        full()
    else:
        unittest.main()
