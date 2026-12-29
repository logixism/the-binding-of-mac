#!/usr/bin/env python3
"""Entry points only the C++ exception tables name.

A catch block is a funclet that returns the address the function goes on at.
Nothing branches to either address, so neither the disassembler nor Ghidra's
analysis reliably makes a function of it, and an exception the game means to
handle would end in "no lifted function". The image names them all: every
frame handler thunk (mov eax, FuncInfo; jmp __CxxFrameHandler3) leads to a
FuncInfo, and that to the unwind actions, the catch funclets and, through the
funclets' `mov eax, <continuation>; ret`, the continuations.

    eh_starts.py <exe> <starts file to extend> [--check]
"""
import struct
import sys
from pathlib import Path

from capstone import CS_ARCH_X86, CS_MODE_32, Cs

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lift"))
from pe import PE32  # noqa: E402

MAGIC = range(0x19930520, 0x19930523)
MARKER = "# C++ exception tables (eh_starts.py)"


def eh_targets(pe):
    """-> {va: kind} for every unwind action, catch funclet and continuation."""
    text = pe.text()
    lo, hi = text.vaddr, text.vaddr + min(text.vsize, text.raw_size)
    code = pe.read(lo, hi - lo)
    u32 = lambda va: struct.unpack("<I", pe.read(va, 4))[0]  # noqa: E731
    in_text = lambda va: lo <= va < hi  # noqa: E731
    in_image = lambda va: pe.image_base <= va < pe.image_base + pe.image_size - 64  # noqa: E731
    infos = set()
    at = code.find(b"\xb8")
    while at >= 0 and at + 10 < len(code):
        if code[at + 5] == 0xE9 or code[at + 5:at + 7] == b"\xff\x25":
            fi = struct.unpack_from("<I", code, at + 1)[0]
            if in_image(fi) and not in_text(fi) and u32(fi) in MAGIC:
                infos.add(fi)
        at = code.find(b"\xb8", at + 1)
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    out, unread = {}, []
    for fi in sorted(infos):
        n_unwind, unwind, n_try, tries = struct.unpack("<IIII", pe.read(fi + 4, 16))
        for i in range(n_unwind):
            act = u32(unwind + 8 * i + 4)
            if in_text(act):
                out.setdefault(act, "unwind")
        for t in range(n_try):
            n_catch, handlers = struct.unpack("<II", pe.read(tries + 20 * t + 12, 8))
            for c in range(n_catch):
                h = u32(handlers + 16 * c + 12)
                if not in_text(h):
                    continue
                out[h] = "catch"
                conts = catch_continuations(md, pe, h, in_text)
                if not conts:
                    unread.append(h)
                for v in conts:
                    out[v] = "continuation"
    return out, infos, unread


def catch_continuations(md, pe, start, in_text):
    """The immediates EAX holds at the funclet's returns."""
    found, seen, work = set(), set(), [(start, None)]
    while work and len(seen) < 4000:
        va, eax = work.pop()
        while (va, eax) not in seen:
            seen.add((va, eax))
            ins = next(md.disasm(pe.read(va, 16), va, 1), None)
            if ins is None:
                break
            m, ops = ins.mnemonic, ins.op_str
            if m == "mov" and ops.startswith("eax, 0x") and in_text(int(ops[5:], 16)):
                eax = int(ops[5:], 16)
            elif m == "call" or ops.startswith("eax,"):
                eax = None
            if m == "ret":
                if eax is not None:
                    found.add(eax)
                break
            if m.startswith("j"):
                if not ops.startswith("0x"):
                    break
                target = int(ops, 16)
                if not in_text(target):
                    break
                if m != "jmp":
                    work.append((target, eax))
                else:
                    va = target
                    continue
            if m == "int3":
                break
            va += ins.size
    return found


def main():
    pe = PE32(sys.argv[1])
    path = Path(sys.argv[2])
    targets, infos, unread = eh_targets(pe)
    text = path.read_text()
    have = {int(line.split("#")[0], 0) for line in text.splitlines() if line.split("#")[0].strip()}
    add = sorted(set(targets) - have)
    kinds = {k: sum(1 for v in targets.values() if v == k) for k in ("unwind", "catch", "continuation")}
    print("eh: %d FuncInfo, %s; %d catch funclet(s) without a readable continuation%s; %d new start(s)"
          % (len(infos), kinds, len(unread), " " + " ".join("0x%08x" % v for v in unread[:8]) if unread else "", len(add)))
    if "--check" not in sys.argv and add:
        path.write_text(text.rstrip("\n") + "\n" + MARKER + "\n" + "".join("0x%08x\n" % v for v in add))
    return 0


if __name__ == "__main__":
    sys.exit(main())
