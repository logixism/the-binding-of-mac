"""Check mac_steam.cpp against the game's exe and the Steamworks SDK headers.

    .scratch/tc/venv/bin/python scripts/recomp/macos/tests/test_steam.py [--live] [--table]

1. Recovers from the exe every Steam interface the game obtains and every
   vtable slot it calls, by following each SteamInternal_ContextInit result
   to the calls it feeds.
2. Asks clang, targeting i686-pc-windows-msvc, for the vtables and structure
   layouts of the SDK headers: MSVC's own slot order, argument types, offsets.
3. Builds test_steam.cpp against a mock Steam and runs it: argument passing
   for every used slot, callbacks, sessions, the read-only switch.
4. Compares the bridge's slot table with 1 and 2.
--live also runs the read-only test against the running Steam client.
--table prints the recovered table.

Needs the SDK 1.61 headers in .scratch/tc/steam/steam and, for --live,
.scratch/tc/steam/libsteam_api.dylib.
"""
import bisect
import collections
import os
import re
import struct
import subprocess
import sys

import capstone
from capstone import x86 as X

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '../../../..'))
sys.path.insert(0, os.path.join(ROOT, 'scripts/recomp/lift'))
from pe import PE32  # noqa: E402

EXE = os.path.join(ROOT, 'tools/isaac-ng.v1.9.7.22.exe')
SDK = os.path.join(ROOT, '.scratch/tc/steam/steam')
DYLIB_DIR = os.path.join(ROOT, '.scratch/tc/steam')
OUT = os.path.join(ROOT, '.scratch/steamtest')

IAT_FIND_OR_CREATE = 0xb43a78
IAT_CONTEXT_INIT = 0xb43a98
IFACE = {
    'STEAMUSERSTATS_INTERFACE_VERSION013': 'ISteamUserStats',
    'STEAMREMOTESTORAGE_INTERFACE_VERSION016': 'ISteamRemoteStorage',
    'STEAMUGC_INTERFACE_VERSION020': 'ISteamUGC',
    'STEAMAPPS_INTERFACE_VERSION008': 'ISteamApps',
    'SteamUtils010': 'ISteamUtils',
    'SteamFriends017': 'ISteamFriends',
    'SteamMatchMaking009': 'ISteamMatchmaking',
    'SteamUser023': 'ISteamUser',
    'SteamNetworking006': 'ISteamNetworking',
}
CALLBACKS = '''GetTicketForWebApiResponse_t PersonaStateChange_t GameLobbyJoinRequested_t
GameRichPresenceJoinRequested_t LobbyEnter_t LobbyDataUpdate_t LobbyChatUpdate_t LobbyMatchList_t LobbyCreated_t
LeaderboardFindResult_t LeaderboardScoresDownloaded_t LeaderboardScoreUploaded_t LeaderboardUGCSet_t
RemoteStorageFileShareResult_t RemoteStorageDownloadUGCResult_t'''.split()
STRUCTS = CALLBACKS + ['LeaderboardEntry_t', 'FriendGameInfo_t']


# ------------------------------------------------------------------- the exe --

class Exe:
    def __init__(self):
        pe = PE32(EXE)
        self.base = pe.image_base
        self.b = bytes(pe.image)
        text = pe.sections[0]
        self.t0, self.t1 = text.vaddr, text.vaddr + text.vsize
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.md.detail = True
        self.cache, self.purges = {}, {}

    def u32(self, va):
        return struct.unpack_from('<I', self.b, va - self.base)[0]

    def cstr(self, va):
        return self.b[va - self.base:self.b.index(b'\0', va - self.base)].decode('latin1')

    def refs(self, value, whole=False):
        end = len(self.b) if whole else self.t1 - self.base
        return [m.start() + self.base for m in re.finditer(re.escape(struct.pack('<I', value)), self.b[:end])]

    def ins(self, a):
        if a not in self.cache:
            self.cache[a] = next(self.md.disasm(self.b[a - self.base:a - self.base + 16], a), None)
        return self.cache[a]

    def purge(self, fn):
        """What a function pops: its first reachable `ret n`."""
        if fn in self.purges:
            return self.purges[fn]
        self.purges[fn] = 0
        seen, work = set(), [fn]
        while work:
            a = work.pop()
            while a not in seen and self.t0 <= a < self.t1:
                seen.add(a)
                i = self.ins(a)
                if i is None or i.mnemonic == 'int3':
                    break
                if i.mnemonic.startswith('ret'):
                    self.purges[fn] = i.operands[0].imm if i.operands else 0
                    return self.purges[fn]
                imm = i.operands and i.operands[0].type == X.X86_OP_IMM
                if i.mnemonic == 'jmp':
                    if not imm:
                        break
                    a = i.operands[0].imm
                    continue
                if i.mnemonic[0] == 'j':
                    work.append(i.operands[0].imm)
                a += i.size
        return self.purges[fn]

    def table_targets(self, i):
        """The cases of `jmp [reg*4 + table]`, bounded by the cmp before it."""
        count = None
        for q in range(i.address - 1, i.address - 40, -1):
            j = self.cache.get(q)
            if j is not None and j.mnemonic == 'cmp' and j.operands[1].type == X.X86_OP_IMM:
                count = j.operands[1].imm + 1
                break
        assert count is not None, 'unbounded jump table at %#x' % i.address
        return [self.u32(i.operands[0].mem.disp + 4 * k) for k in range(count)]

    def contexts(self):
        """The static { init, counter, interface } blocks: address -> version."""
        out = {}
        for r in self.refs(IAT_FIND_OR_CREATE):
            fn = self.b.rfind(b'\x55\x8b\xec\x68', 0, r - self.base) + self.base   # push ebp; mov ebp,esp; push version
            version = self.cstr(self.u32(fn + 4))
            for c in self.refs(fn, whole=True):
                out[c] = version
        return out

    def context_calls(self, ctx):
        """`push ctx; ...; call ContextInit`: the calls that use one push."""
        found = set()
        for r in self.refs(ctx):
            assert self.b[r - 1 - self.base] == 0x68, 'context %#x used other than by push at %#x' % (ctx, r)
            work, seen = [r + 4], set()
            while work:
                a = work.pop()
                if a in seen:
                    continue
                seen.add(a)
                i = self.ins(a)
                if i.mnemonic == 'call':
                    assert i.operands[0].type != X.X86_OP_IMM, hex(a)
                    found.add(a)
                    continue
                if i.mnemonic == 'jmp':
                    work.append(i.operands[0].imm)
                    continue
                if i.mnemonic[0] == 'j':
                    work.append(i.operands[0].imm)
                work.append(a + i.size)
        return found

    def method_calls(self, call, purge_of):
        """Follow one ContextInit result: slot -> interface -> vtable -> method."""
        SUB = {'al': 'eax', 'ah': 'eax', 'ax': 'eax', 'bl': 'ebx', 'cl': 'ecx', 'dl': 'edx', 'cx': 'ecx', 'dx': 'edx'}
        hits, seen = set(), set()
        work = [(call + self.ins(call).size, 0, frozenset({('eax', ('slot', 0))}))]
        while work:
            a, sp, st = work.pop()
            if (a, sp, st) in seen or not st:
                continue
            seen.add((a, sp, st))
            assert len(seen) < 100000, 'no fixpoint from %#x' % call
            d = dict(st)
            i = self.ins(a)
            if i is None or i.mnemonic == 'int3' or i.mnemonic.startswith('ret'):
                continue
            mn, ops, pc = i.mnemonic, i.operands, a + i.size

            def key(o):
                if o.type == X.X86_OP_REG:
                    return i.reg_name(o.reg)
                if o.type == X.X86_OP_MEM and o.mem.base and not o.mem.index:
                    b = i.reg_name(o.mem.base)
                    if b == 'ebp':
                        return ('ebp', o.mem.disp)
                    if b == 'esp':
                        return ('esp', sp + o.mem.disp)
                return None

            def value(o):
                k = key(o)
                if k in d:
                    return d[k]
                if o.type == X.X86_OP_MEM and o.mem.base and not o.mem.index:
                    v = d.get(i.reg_name(o.mem.base))
                    if v and v[0] == 'slot' and o.mem.disp == 0:
                        return ('iface', 0)
                    if v and v[0] == 'iface' and o.mem.disp == 0:
                        return ('vtable', 0)
                    if v and v[0] == 'vtable':
                        return ('method', o.mem.disp)
                return None

            if mn == 'mov':
                k, v = key(ops[0]), value(ops[1])
                if k is None:
                    assert not v, 'Steam pointer escapes at %#x' % a
                elif v:
                    d[k] = v
                else:
                    d.pop(SUB.get(k, k), None)
            elif mn == 'push':
                sp -= 4
                d.pop(('esp', sp), None)
            elif mn == 'pop':
                d.pop(key(ops[0]), None)
                sp += 4
            elif mn == 'call':
                v = value(ops[0])
                if v:
                    assert v[0] == 'method', hex(a)
                    hits.add((v[1], a))
                    sp += purge_of(v[1])
                elif ops[0].type == X.X86_OP_IMM:
                    sp += self.purge(ops[0].imm)
                for r in ('eax', 'ecx', 'edx'):
                    d.pop(r, None)
            elif mn == 'jmp':
                if ops[0].type == X.X86_OP_IMM:
                    work.append((ops[0].imm, sp, frozenset(d.items())))
                elif ops[0].type == X.X86_OP_MEM and ops[0].mem.index:
                    work += [(t, sp, frozenset(d.items())) for t in self.table_targets(i)]
                else:
                    assert not value(ops[0]), 'tail call to a Steam method at %#x' % a
                continue
            elif mn[0] == 'j':
                work.append((ops[0].imm, sp, frozenset(d.items())))
            elif mn in ('add', 'sub') and i.reg_name(ops[0].reg if ops[0].type == X.X86_OP_REG else 0) == 'esp':
                sp += ops[1].imm if mn == 'add' else -ops[1].imm
            elif mn not in ('cmp', 'test') and ops and ops[0].type == X.X86_OP_REG:
                r = i.reg_name(ops[0].reg)
                d.pop(SUB.get(r, r), None)
            work.append((pc, sp, frozenset(d.items())))
        return hits


def recover(sigs):
    exe = Exe()
    table = collections.defaultdict(set)
    guards = collections.Counter()
    for ctx, version in exe.contexts().items():
        name = IFACE[version]
        for call in exe.context_calls(ctx):
            hits = exe.method_calls(call, lambda off: sigs[name][off // 4]['bytes'])
            for off, site in hits:
                table[name, off // 4].add(site)
            guards[name] += not hits
    return table, guards


# ------------------------------------------------------------------- the ABI --

EIGHT = set('''CSteamID CGameID uint64 int64 double SteamAPICall_t SteamLeaderboard_t SteamLeaderboardEntries_t UGCHandle_t
PublishedFileId_t PublishedFileUpdateHandle_t UGCFileWriteStreamHandle_t UGCQueryHandle_t UGCUpdateHandle_t'''.split())
FOUR = set('''bool int int32 uint32 uint16 uint8 float AppId_t DepotId_t AccountID_t RTime32 HAuthTicket HSteamUser
FriendsGroupID_t SNetSocket_t SNetListenSocket_t SteamAPIWarningMessageHook_t'''.split())


def arg_bytes(ret, params):
    n = 4 if ret in ('CSteamID', 'CGameID', 'SteamIPAddress_t') else 0
    for p in params:
        if p[-1] in '*&' or p in FOUR or re.fullmatch(r'E[A-Z]\w+', p):
            n += 4
        elif p in EIGHT:
            n += 8
        elif p == 'SteamIPAddress_t':
            n += 20
        else:
            raise SystemExit('unknown parameter type ' + p)
    return n


def dump_abi(target):
    """clang's vtable and record layouts for one target."""
    win = 'windows' in target
    src = os.path.join(OUT, 'abi.cpp')
    stub = os.path.join(OUT, 'winstub')
    os.makedirs(stub, exist_ok=True)
    with open(os.path.join(stub, 'string.h'), 'w') as f:
        f.write('#pragma once\nextern "C" { void *memcpy(void*,const void*,unsigned); void *memset(void*,int,unsigned);'
                'int memcmp(const void*,const void*,unsigned); char *strncpy(char*,const char*,unsigned);'
                'unsigned strlen(const char*); int strcmp(const char*,const char*); char *strcpy(char*,const char*);'
                'int snprintf(char*,unsigned,const char*,...); }\n')
    for h in ('stdlib', 'stdio', 'assert', 'time', 'wchar', 'math'):
        open(os.path.join(stub, h + '.h'), 'w').write('#pragma once\n')
    with open(src, 'w') as f:
        f.write('#include <stdint.h>\n#include <stddef.h>\n#include "steam_api.h"\n')
        for c in list(IFACE.values()) + ['CCallbackBase']:
            f.write('struct D_%s : %s { D_%s(); }; D_%s::D_%s() {}\n' % ((c,) * 5))
    cmd = ['clang', '--target=' + target, '-std=c++14', '-w', '-I' + SDK, '-Xclang', '-fdump-vtable-layouts',
           '-Xclang', '-fdump-record-layouts-complete', '-c', '-emit-llvm', '-o', os.devnull, src]
    if win:
        cmd[2:2] = ['-fms-extensions', '-fms-compatibility', '-D_WIN32', '-ffreestanding', '-nostdlibinc', '-I' + stub]
    text = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    vt, cur = {}, None
    for line in text.splitlines():
        m = re.match(r"V(?:FT|t)able for '(?:D_)?(\w+)'", line)
        if m:
            cur = None if m[1] in vt else vt.setdefault(m[1], [])        # the base is dumped again
            continue
        m = re.match(r'\s+\d+ \| (.*?)(\w+)::(\w+)\((.*)\)(?: const)? \[pure\]', line)
        if m and cur is not None:
            params = [p.strip() for p in m[4].split(',')] if m[4] else []
            cur.append({'name': m[3], 'ret': m[1].strip(), 'params': params, 'bytes': arg_bytes(m[1].strip(), params),
                        'decl': '%s%s(%s)' % (m[1], m[3], m[4])})
        elif not line.strip():
            cur = None
    rec = {}
    for block in text.split('*** Dumping AST Record Layout')[1:]:
        lines = block.strip('\n').splitlines()
        m = re.match(r'\s*0 \| (?:struct|class) (\w+)$', lines[0])
        if not m or m[1] not in STRUCTS:
            continue
        size = int(re.search(r'\[sizeof=(\d+)', block)[1])
        fields = []
        for line in lines[1:]:
            f = re.match(r'\s*(\d+) \|   (\S.*) (m_\w+)$', line)         # direct members only
            if f:
                fields.append((f[3], int(f[1]), f[2]))
        rec[m[1]] = (size, fields)
    return vt, rec


def field_size(ctype):
    m = re.fullmatch(r'(.*?)\s*\[(\w+)\]', ctype)
    if m:
        return int(m[2]) * field_size(m[1])
    ctype = re.sub(r'^(class|struct|enum) ', '', ctype)
    if ctype in EIGHT:
        return 8
    if ctype in ('bool', '_Bool', 'uint8', 'char'):
        return 1
    if ctype == 'uint16':
        return 2
    assert ctype in FOUR or ctype[0] == 'E', ctype
    return 4


def write_layouts(win, mac):
    ids = {}
    for name in os.listdir(SDK):
        text = open(os.path.join(SDK, name), encoding='utf-8', errors='replace').read()
        for m in re.finditer(r'struct (\w+)\s*\{\s*enum \{ k_iCallback = (\w+) \+ (\d+) \}', text):
            ids[m[1]] = '%s + %s' % (m[2], m[3])
    with open(os.path.join(OUT, 'layouts.inc'), 'w') as f:
        for s in CALLBACKS:
            (ws, wf), (ms, mf) = win[s], mac[s]
            assert [x[0] for x in wf] == [x[0] for x in mf] and wf, s
            f.write('{ "%s", %s, %d, %d, {' % (s, ids[s], ms, ws))
            f.write(', '.join('{%d,%d,%d}' % (m[1], w[1], field_size(w[2])) for w, m in zip(wf, mf)))
            f.write('} },\n')


# --------------------------------------------------------------------- build --

CFLAGS = '''-O2 -Wall -Wno-unused-parameter -ffp-contract=off -fno-strict-aliasing -DISAAC_NATIVE=1
-Werror=pointer-to-int-cast -Werror=int-to-pointer-cast -Werror=int-to-void-pointer-cast -std=c++17'''.split()
INCLUDES = [os.path.join(ROOT, 'scripts/recomp', d) for d in
            ('macos/include', 'macos/src', 'macos/compat', 'host/include', 'host/generated', 'lift')]


def build(live):
    exe = os.path.join(OUT, 'test_steam_live' if live else 'test_steam_mock')
    cmd = ['clang++', *CFLAGS, *['-I' + i for i in INCLUDES], '-isystem', SDK, '-I' + OUT,
           os.path.join(ROOT, 'scripts/recomp/macos/src/mac_steam.cpp'),
           os.path.join(ROOT, 'scripts/recomp/macos/tests/test_steam.cpp'), '-o', exe]
    cmd += ['-L' + DYLIB_DIR, '-lsteam_api', '-Wl,-rpath,' + DYLIB_DIR] if live else ['-DSTEAM_MOCK']
    subprocess.run(cmd, check=True)
    if live:            # the dylib's install name is @loader_path/...
        link = os.path.join(OUT, 'libsteam_api.dylib')
        if not os.path.exists(link):
            os.symlink(os.path.join(DYLIB_DIR, 'libsteam_api.dylib'), link)
    return exe


def run(exe, *args, **env):
    e = {k: v for k, v in os.environ.items() if not k.startswith('ISAAC_STEAM')}
    e.update(env)
    r = subprocess.run([exe, *args], env=e, cwd=OUT, capture_output=True, text=True, timeout=120)
    return r.returncode, r.stdout, r.stderr


def main():
    os.makedirs(OUT, exist_ok=True)
    win_vt, win_rec = dump_abi('i686-pc-windows-msvc')
    mac_vt, mac_rec = dump_abi('arm64-apple-macos12')
    assert [m['decl'] for m in win_vt['CCallbackBase']] == [
        'void Run(void *, bool, SteamAPICall_t)', 'void Run(void *)', 'int GetCallbackSizeBytes()']
    assert win_rec['FriendGameInfo_t'] == mac_rec['FriendGameInfo_t']
    write_layouts(win_rec, mac_rec)

    table, guards = recover(win_vt)
    versions = {v: k for k, v in IFACE.items()}
    if '--table' in sys.argv:
        for (iface, n), sites in sorted(table.items()):
            print('| %s | %s | +0x%03x | %d | `%s` | %d | %s |' % (
                iface, versions[iface], 4 * n, n, win_vt[iface][n]['decl'], len(sites),
                ' '.join('%06x' % s for s in sorted(sites))))
        print('null checks only:', dict(guards))
    print('exe: %d interfaces, %d slots, %d call sites' % (
        len({k[0] for k in table}), len(table), sum(map(len, table.values()))))

    failed = 0
    mock = build(False)
    for args, env in ((['slots'], {}), (['slots'], {'ISAAC_STEAM_READONLY': '1'}), (['calls'], {}),
                      (['readonly'], {'ISAAC_STEAM_READONLY': '1'}), (['off'], {'ISAAC_STEAM': '0'})):
        code, out, err = run(mock, *args, **env)
        print('mock %s %s: %s' % (args[0], env or '', 'ok' if code == 0 else 'FAILED'))
        if code:
            failed += 1
            print(out[-3000:], err[-3000:])
        if args == ['slots'] and not env:
            slots_out = out

    bridged = {}
    for line in slots_out.splitlines():
        m = re.match(r'SLOT (\w+) (\d+) (\w+)::(\w+) bytes=(\d+) host=(\d+)$', line)
        if m:
            bridged[m[1], int(m[2])] = (m[4], int(m[5]), int(m[6]))
        m = re.match(r'IFACE (\w+) (\d+)$', line)
        if m and len(win_vt[m[1]]) != int(m[2]):
            failed += 1
            print('FAILED %s has %d slots, bridge has %s' % (m[1], len(win_vt[m[1]]), m[2]))
    for key, (name, nbytes, host) in sorted(bridged.items()):
        w, h = win_vt[key[0]][key[1]], mac_vt[key[0]][host]
        if (w['name'], w['bytes']) != (name, nbytes) or w['decl'] != h['decl']:
            failed += 1
            print('FAILED %s slot %d: MSVC %s (%d bytes), bridge %s (%d bytes) -> host %s' % (
                *key, w['decl'], w['bytes'], name, nbytes, h['decl']))
    missing = sorted(set(table) - set(bridged))
    extra = sorted(set(bridged) - set(table))
    if missing:
        failed += 1
        print('FAILED: called by the game, not bridged:', missing)
    print('bridge: %d slots agree with MSVC; not called by the game: %s' % (
        len(bridged), ', '.join('%s::%s' % (k[0], bridged[k][0]) for k in extra) or 'none'))

    if '--live' in sys.argv:
        code, out, err = run(build(True), 'live', ISAAC_STEAM_READONLY='1', SteamAppId='250900')
        print(out + err)
        print('live: %s' % ('ok' if code == 0 else 'FAILED (%d)' % code))
        failed += code != 0
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
