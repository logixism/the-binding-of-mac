#!/usr/bin/env python3
"""Functions the image reaches only through a stored code pointer.

MSVC emits an inline getter out of line only when its address is taken, so
nothing calls it and neither Ghidra nor the PE index makes a function of it.
The relocation table names every absolute address in the image. The ones that
point into .text are jump tables, which the instruction using them gives away,
exception handler thunks, which the host stands in for, and functions.

    pointer_starts.py <exe> <starts file to extend>
    pointer_starts.py <exe> --lifted <dir> <glob>    fail if one was not lifted
"""
import re
import struct
import sys
from pathlib import Path

import pefile
from capstone import CS_ARCH_X86, CS_MODE_32, Cs
from capstone.x86 import X86_OP_IMM

MARKER = "# relocated code pointers (pointer_starts.py)"


def pointers(exe):
    """-> {target in .text: [addresses holding it]}, tables and handlers left out."""
    pe = pefile.PE(str(exe))
    base, img = pe.OPTIONAL_HEADER.ImageBase, pe.get_memory_mapped_image()
    text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
    lo, hi = text.VirtualAddress, text.VirtualAddress + text.Misc_VirtualSize
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    md.detail = True

    def immediate(at, value):
        """Does an instruction ending in the four bytes at `at`, or holding them
        before a further immediate, use them as a plain value?"""
        if img[at - 3:at - 1] == b"\xff\x24":              # jmp [reg*4 + table]
            return False
        for back in (1, 2, 3, 6, 7):
            ins = next(md.disasm(img[at - back:at + 12], base + at - back, 1), None)
            if ins is None or ins.size < back + 4 or ins.imm_offset != back:
                continue
            if ins.mnemonic in ("push", "mov", "cmp") and any(o.type == X86_OP_IMM and o.imm & 0xFFFFFFFF == value
                                                              for o in ins.operands):
                return True
        return False

    found = {}
    for block in pe.DIRECTORY_ENTRY_BASERELOC:
        for e in block.entries:
            if e.type != 3:
                continue
            value = struct.unpack_from("<I", img, e.rva)[0]
            if lo <= value - base < hi and (not lo <= e.rva < hi or immediate(e.rva, value)):
                found.setdefault(value, []).append(base + e.rva)
    # __ehhandler$...: [nop nop] mov edx, [esp + 8]; lea eax, ... or nop nop mov eax, FuncInfo; jmp
    return {v: s for v, s in found.items()
            if b"\x8b\x54\x24\x08\x8d" not in img[v - base:v - base + 8]
            and img[v - base:v - base + 3] != b"\x90\x90\xb8" and img[v - base] != 0xCC}


def main():
    found = pointers(sys.argv[1])
    if sys.argv[2] == "--lifted":
        have = set()
        for f in Path(sys.argv[3]).glob(sys.argv[4]):
            have.update(int(m, 16) for m in re.findall(r"^void sub_([0-9a-f]{8})\(CpuState \*restrict s\) \{", f.read_text(), re.M))
        missing = sorted(set(found) - have)
        print("pointers: %d code pointers, %d not lifted" % (len(found), len(missing)))
        for v in missing[:40]:
            print("  0x%08x stored at %s" % (v, " ".join("0x%08x" % s for s in found[v][:4])))
        return 1 if missing else 0
    path = Path(sys.argv[2])
    text = path.read_text()
    have = {int(line.split("#")[0], 0) for line in text.splitlines() if line.split("#")[0].strip()}
    add = sorted(set(found) - have)
    print("pointers: %d code pointers, %d new start(s)%s" % (len(found), len(add), "".join(" 0x%08x" % v for v in add[:60])))
    if add:
        path.write_text(text.rstrip("\n") + "\n" + MARKER + "\n" + "".join("0x%08x\n" % v for v in add))
    return 0


if __name__ == "__main__":
    sys.exit(main())
