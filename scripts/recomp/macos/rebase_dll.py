#!/usr/bin/env python3
"""Relocate a 32-bit DLL to a new image base.

The game's Lua is a DLL. The macOS build lifts it like the game itself, and the
lifter works on absolute addresses, so the file is first moved to the slot
isaac_native.h gives it: every HIGHLOW fixup is applied and ImageBase rewritten.

    rebase_dll.py <in.dll> <out.dll> <base>
"""
import struct
import sys
from pathlib import Path


def rebase(data: bytes, base: int) -> bytes:
    d = bytearray(data)
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[:2] != b"MZ" or d[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a PE file")
    nsec, opt_size = struct.unpack_from("<H12xH", d, pe + 6)
    opt = pe + 24
    if struct.unpack_from("<H", d, opt)[0] != 0x10B:
        raise ValueError("not a PE32 file")
    old = struct.unpack_from("<I", d, opt + 28)[0]
    secs = [struct.unpack_from("<IIII", d, opt + opt_size + 40 * i + 8) for i in range(nsec)]

    def off(rva):
        for vsize, va, rsize, raw in secs:
            if va <= rva < va + rsize:
                return raw + rva - va
        raise ValueError("fixup outside file data: rva 0x%x" % rva)

    rva, size = struct.unpack_from("<II", d, opt + 96 + 5 * 8)
    if not size:
        raise ValueError("no relocation directory")
    delta = (base - old) & 0xFFFFFFFF
    pos, end = off(rva), off(rva) + size
    while pos < end:
        page, block = struct.unpack_from("<II", d, pos)
        if not block:
            break
        for k in range(pos + 8, pos + block, 2):
            entry = struct.unpack_from("<H", d, k)[0]
            kind, at = entry >> 12, page + (entry & 0xFFF)
            if kind == 0:
                continue
            if kind != 3:
                raise ValueError("unsupported relocation type %d" % kind)
            o = off(at)
            struct.pack_into("<I", d, o, (struct.unpack_from("<I", d, o)[0] + delta) & 0xFFFFFFFF)
        pos += block
    struct.pack_into("<I", d, opt + 28, base)
    return bytes(d)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    Path(sys.argv[2]).write_bytes(rebase(Path(sys.argv[1]).read_bytes(), int(sys.argv[3], 0)))
