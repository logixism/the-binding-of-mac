#!/usr/bin/env python3
"""Generate the marshalling between the game's 32-bit EOS calls and the native SDK.

    gen_eos.py <game.exe> <eos-include-dir> <out-dir>     writes eos_shims.inc
    gen_eos.py --check <game.exe> <object or archive>...  imports without a strong shim

The functions come from the exe's import table; their signatures, structs and
handle types from the SDK headers. For every struct the game can reach this
emits a guest mirror (4-byte pointers), and pins each offset and size to what
clang computes for the real header on i686-pc-windows-msvc. mac_eos.c includes
the result, supplies the runtime it uses, and writes the functions in MANUAL
by hand.
"""
import re
import subprocess
import sys
from pathlib import Path

import pefile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "host"))
from gen_shims import c_ident  # noqa: E402

DLL = "EOSSDK-Win32-Shipping.dll"
HEADERS = ["eos_sdk.h", "eos_logging.h", "eos_version.h", "eos_auth.h", "eos_connect.h", "eos_lobby.h",
           "eos_p2p.h", "eos_presence.h", "eos_friends.h", "eos_ui.h", "eos_userinfo.h",
           "eos_integratedplatform.h"]

# Written by hand in mac_eos.c.
MANUAL = {"EOS_Initialize", "EOS_Shutdown", "EOS_Platform_Create", "EOS_Platform_Release",
          "EOS_Platform_Tick", "EOS_Logging_SetCallback", "EOS_IntegratedPlatformOptionsContainer_Add"}
# Structs only that code names: (struct, direction). "mirror" is the layout alone.
EXTRA = [("EOS_IntegratedPlatform_Steam_Options", "in"), ("EOS_LogMessage", "mirror")]

# array field -> its element count
COUNTS = {
    ("EOS_PresenceModification_SetDataOptions", "Records"): "RecordsCount",
    ("EOS_Presence_Info", "Records"): "RecordsCount",
    ("EOS_Connect_QueryExternalAccountMappingsOptions", "ExternalAccountIds"): "ExternalAccountIdCount",
    ("EOS_Connect_QueryProductUserIdMappingsOptions", "ProductUserIds"): "ProductUserIdCount",
    ("EOS_Lobby_CreateLobbyOptions", "AllowedPlatformIds"): "AllowedPlatformIdsCount",
    ("EOS_LobbyDetails_Info", "AllowedPlatformIds"): "AllowedPlatformIdsCount",
}
# Windows-only or reserved: the Mac SDK must see NULL. A value is reported.
DROPPED = {"Reserved", "PlatformSpecificOptions", "SystemSpecificOptions", "SystemInitializeOptions",
           "SystemAuthCredentialsOptions", "InitOptions", "AllocateMemoryFunction",
           "ReallocateMemoryFunction", "ReleaseMemoryFunction"}
# Polled every frame: the trace prints these only when the result changes.
POLLED = re.compile(r"_Get\w+Interface$|_GetNextReceivedPacketSize$")

STRINGS = {"const char*", "EOS_LobbyId", "EOS_IntegratedPlatformType"}
SCALARS = {"int32_t": 4, "uint32_t": 4, "EOS_Bool": 4, "uint8_t": 1, "uint16_t": 2, "int64_t": 8,
           "uint64_t": 8, "double": 8, "EOS_UI_EventId": 8, "EOS_NotificationId": 8,
           "EOS_ELobbyAttributeType": 4}
GUEST_INT = {1: "uint8_t", 2: "uint16_t", 4: "uint32_t", 8: "uint64_t"}


def imports(exe):
    pe = pefile.PE(str(exe), fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
    return [i.name.decode() for d in pe.DIRECTORY_ENTRY_IMPORT
            if d.dll.decode().lower() == DLL.lower() for i in d.imports]


class Sdk:
    def __init__(self, inc):
        text = ""
        for f in sorted(Path(inc).glob("*.h")) + sorted(Path(inc).glob("*.inl")):
            t = f.read_text(encoding="utf-8", errors="replace")
            text += re.sub(r"//.*", "", re.sub(r"/\*.*?\*/", "", t, flags=re.S))
        self.funcs = {m[2]: (norm(m[1]), split_params(m[3])) for m in
                      re.finditer(r"EOS_DECLARE_FUNC\(([^)]*)\)\s*(EOS_\w+)\((.*?)\);", text, re.S)}
        self.structs = {m[1]: fields(m[2]) for m in
                        re.finditer(r"EOS_STRUCT\((\w+),\s*\((.*?)\n\)\);", text, re.S)}
        self.callbacks = {m[1]: split_params(m[2])[0][0] for m in
                          re.finditer(r"EOS_DECLARE_CALLBACK\((EOS_\w+),(.*?)\);", text, re.S)}
        self.handles = set(re.findall(r"typedef struct \w+\s*\*\s*(\w+);", text))
        self.enums = set(re.findall(r"EOS_ENUM(?:_START)?\((\w+)", text))
        self.latest = {m[1]: m[2] for m in re.finditer(r"#define (EOS_\w+_API_LATEST)\s+(\d+)", text)}


def norm(t):
    t = re.sub(r"\s+", " ", t).strip()
    return re.sub(r"\s*\*\s*", "*", t)


def split_params(s):
    out = []
    for p in filter(None, (x.strip() for x in s.split(","))):
        if p != "void":
            m = re.match(r"(.*?)(\w+)$", p, re.S)
            out.append((norm(m[1]), m[2]))
    return out


def fields(body):
    out = []
    u = re.search(r"union\s*\{(.*?)\}\s*(\w+)\s*;", body, re.S)
    if u:
        body = body[:u.start()] + "UNION %s;" % u[2] + body[u.end():]
    for d in filter(None, (x.strip() for x in body.split(";"))):
        m = re.match(r"(.*?)(\w+)\s*(\[\w+\])?$", d, re.S)
        out.append((norm(m[1]), m[2], m[3] or ""))
    return out


def base(t):
    return t.replace("const ", "").rstrip("*")


class Gen:
    def __init__(self, sdk, names):
        self.sdk, self.names = sdk, names
        self.funcs = [re.sub(r"^_|@\d+$", "", n) for n in names]
        self.dirs, self.order, self.out = {}, [], []
        self.used_handles, self.cbs = set(), {}
        self.release = {}            # struct -> its release function
        self.acquired = set()        # handle types with a release function
        for f in self.funcs:
            if f.endswith("_Release") and f not in MANUAL:
                t = sdk.funcs[f][1][0][0]
                if base(t) in sdk.structs:
                    self.release[base(t)] = f
                else:
                    self.acquired.add(t)
        for f in self.funcs:
            for t, _ in sdk.funcs[f][1]:
                if t.replace("const ", "") in sdk.callbacks:
                    self.reach(base(sdk.callbacks[t.replace("const ", "")]), "out")
                elif t.endswith("**"):
                    self.reach(base(t), "out")
                elif base(t) in sdk.structs and t.startswith("const "):
                    self.reach(base(t), "in")
                elif base(t) in sdk.structs:
                    self.reach(base(t), "pod")
        for s, d in EXTRA:
            self.reach(s, d)

    def is_scalar(self, t):
        return t in SCALARS or t in self.sdk.enums

    def size(self, t):
        return SCALARS.get(t, 4)

    def pod(self, s):
        """Same bytes on both sides: no pointer and no handle in it."""
        return all(self.is_scalar(t) or (t == "char" and a) for t, _, a in self.sdk.structs[s])

    def reach(self, s, d):
        seen = self.dirs.setdefault(s, set())
        if d in seen:
            return
        seen.add(d)
        for t, _, _ in self.sdk.structs[s]:
            if base(t) in self.sdk.structs:
                self.reach(base(t), d)
        if s not in self.order:
            self.order.append(s)

    def kind(self, t):
        self.used_handles.add(t)
        return "K_" + t

    # ---- guest mirrors, pinned to the 32-bit ABI
    def guest_type(self, t):
        if t in ("float", "double", "int32_t", "int64_t", "char"):
            return t
        if self.is_scalar(t):
            return GUEST_INT[self.size(t)]
        if t in self.sdk.structs:
            return "G_" + t
        return "uint32_t"

    def mirrors(self, inc):
        rows = [(s, f[1]) for s in self.order for f in self.sdk.structs[s]]
        src = "".join('#include "%s"\n' % h for h in HEADERS)
        src += "const unsigned layout[] = {\n"
        src += "".join("1 + sizeof(%s),\n" % s for s in self.order)     # never 0: .long, not .zero
        src += "".join("1 + __builtin_offsetof(%s, %s), 1 + sizeof(((%s *)0)->%s),\n" % (s, f, s, f) for s, f in rows)
        src += "};\n"
        asm = subprocess.run(["clang", "-target", "i686-pc-windows-msvc", "-ffreestanding",
                              "-Wno-missing-prototype-for-cc", "-x", "c", "-S",
                              "-o", "-", "-I", str(inc), "-"], input=src, text=True, check=True,
                             stdout=subprocess.PIPE).stdout
        table = asm.split("_layout:", 1)[1].split(".section", 1)[0]
        nums = [int(x) - 1 for x in re.findall(r"^\s*\.long\s+(\d+)", table, re.M)]
        if len(nums) != len(self.order) + 2 * len(rows):
            sys.exit("could not read the i686 layout back from clang")
        sizes, rest = nums[:len(self.order)], iter(nums[len(self.order):])
        self.w("/* Guest layouts. The numbers are clang's for i686-pc-windows-msvc. */")
        for s, n in zip(self.order, sizes):
            self.w("typedef struct G_%s {" % s)
            for t, f, a in self.sdk.structs[s]:
                if t == "UNION":
                    self.w("    union { int64_t AsInt64; double AsDouble; int32_t AsBool; uint32_t AsUtf8; } %s;" % f)
                else:
                    self.w("    %s %s%s;" % (self.guest_type(t), f, a))
            self.w("} G_%s;" % s)
            self.w("_Static_assert(sizeof(G_%s) == %d, \"size\");" % (s, n))
            for t, f, a in self.sdk.structs[s]:
                self.w("_Static_assert(offsetof(G_%s, %s) == %d && sizeof(((G_%s *)0)->%s) == %d, \"%s\");"
                       % (s, f, next(rest), s, f, next(rest), f))
            if self.pod(s):
                self.w("_Static_assert(sizeof(%s) == %d, \"identical on both sides\");" % (s, n))
                for _, f, _ in self.sdk.structs[s]:
                    self.w("_Static_assert(offsetof(%s, %s) == offsetof(G_%s, %s), \"%s\");" % (s, f, s, f, f))
        self.w("")

    # ---- guest -> host
    def g2h(self, s):
        if self.pod(s) and s not in {n for n, _ in EXTRA} and not s.endswith("Options"):
            return
        self.w("static inline void g2h_%s(%s *h, const G_%s *g, struct arena *a) {" % (s, s, s))
        self.w("    (void)a;")
        for t, f, a in self.sdk.structs[s]:
            cnt = COUNTS.get((s, f))
            if t == "UNION":
                self.w("    if (g->ValueType == EOS_AT_STRING) h->%s.AsUtf8 = HP(g->%s.AsUtf8);" % (f, f))
                self.w("    else if (g->ValueType == EOS_AT_BOOLEAN) h->%s.AsBool = g->%s.AsBool;" % (f, f))
                self.w("    else h->%s.AsInt64 = g->%s.AsInt64;" % (f, f))
            elif f in DROPPED:
                self.w("    h->%s = NULL;" % f)
                self.w("    if (g->%s) eos_dropped(\"%s.%s\");" % (f, s, f))
            elif a:
                self.w("    memcpy(h->%s, g->%s, sizeof h->%s);" % (f, f, f))
            elif self.is_scalar(t):
                self.w("    h->%s = (%s)g->%s;" % (f, t, f))
            elif t in STRINGS:
                self.w("    h->%s = HP(g->%s);" % (f, f))
            elif t in self.sdk.handles:
                self.w("    h->%s = (%s)handle_host(%s, g->%s);" % (f, t, self.kind(t), f))
            elif t in self.sdk.structs:
                self.w("    g2h_%s(&h->%s, &g->%s, a);" % (t, f, f))
            elif cnt and base(t) in self.sdk.handles:
                self.ids(f, cnt, base(t), "(%s)handle_host(%s, isaac_r32(g->%s + 4u * i))"
                         % (base(t), self.kind(base(t)), f))
            elif cnt and t == "const char**":
                self.ids(f, cnt, "const char *", "HP(isaac_r32(g->%s + 4u * i))" % f)
            elif base(t) in self.sdk.structs and not self.pod(base(t)):
                b = base(t)
                n = "(uint32_t)g->%s" % cnt if cnt else "1u"
                self.w("    h->%s = NULL;" % f)
                self.w("    if (g->%s) {" % f)
                self.w("        %s *v = arena_take(a, %s, sizeof *v);" % (b, n))
                self.w("        for (uint32_t i = 0; i < %s; ++i) {" % n)
                self.w("            G_%s e;" % b)
                self.w("            memcpy(&e, isaac_g(g->%s + i * (uint32_t)sizeof e), sizeof e);" % f)
                self.w("            g2h_%s(&v[i], &e, a);" % b)
                self.w("        }")
                self.w("        h->%s = v;" % f)
                self.w("    }")
            elif t.endswith("*"):          # bytes that are the same on both sides
                self.w("    h->%s = HP(g->%s);" % (f, f))
            else:
                sys.exit("no conversion for %s %s.%s" % (t, s, f))
        self.w("}")

    def ids(self, f, cnt, ty, expr):
        self.w("    h->%s = NULL;" % f)
        self.w("    if (g->%s) {" % f)
        self.w("        %s *v = arena_take(a, g->%s, sizeof *v);" % (ty, cnt))
        self.w("        for (uint32_t i = 0; i < g->%s; ++i) v[i] = %s;" % (cnt, expr))
        self.w("        h->%s = v;" % f)
        self.w("    }")

    # ---- host -> guest: one block per top-level struct, sized first
    def h2g(self, s):
        if self.pod(s):
            return
        size, fill = [], []
        for t, f, a in self.sdk.structs[s]:
            cnt = COUNTS.get((s, f))
            b = base(t)
            if t == "UNION":
                size.append("    if (h->ValueType == EOS_AT_STRING) n += str_size(h->%s.AsUtf8);" % f)
                fill.append("    if (h->ValueType == EOS_AT_STRING) g->%s.AsUtf8 = put_str(b, h->%s.AsUtf8);" % (f, f))
                fill.append("    else if (h->ValueType == EOS_AT_BOOLEAN) g->%s.AsBool = h->%s.AsBool;" % (f, f))
                fill.append("    else g->%s.AsInt64 = h->%s.AsInt64;" % (f, f))
            elif f == "ClientData":
                fill.append("    g->ClientData = client_data;")
            elif a:
                fill.append("    memcpy(g->%s, h->%s, sizeof g->%s);" % (f, f, f))
            elif self.is_scalar(t):
                fill.append("    g->%s = (%s)h->%s;" % (f, self.guest_type(t), f))
            elif t in STRINGS:
                size.append("    n += str_size(h->%s);" % f)
                fill.append("    g->%s = put_str(b, h->%s);" % (f, f))
            elif t in self.sdk.handles:
                fill.append("    g->%s = handle_guest(%s, h->%s);" % (f, self.kind(t), f))
            elif b in self.sdk.structs and self.pod(b) or cnt and self.is_scalar(b):
                n = "sizeof *h->%s" % f + (" * (size_t)h->%s" % cnt if cnt else "")
                size.append("    if (h->%s) n += A8(%s);" % (f, n))
                fill.append("    g->%s = put_bytes(b, h->%s, %s);" % (f, f, n))
            elif b in self.sdk.structs and t.endswith("*"):
                n = "(uint32_t)h->%s" % cnt if cnt else "1u"
                size.append("    if (h->%s) for (uint32_t i = 0; i < %s; ++i) n += size_%s(&h->%s[i]);" % (f, n, b, f))
                fill.append("    if (h->%s) {" % f)
                fill.append("        G_%s *v = block_take(b, %s * sizeof *v);" % (b, n))
                fill.append("        for (uint32_t i = 0; i < %s; ++i) h2g_%s(b, &v[i], &h->%s[i]);" % (n, b, f))
                fill.append("        g->%s = isaac_va(v);" % f)
                fill.append("    }")
            else:
                sys.exit("no conversion for %s %s.%s" % (t, s, f))
        cd = ", uint32_t client_data" if any(f == "ClientData" for _, f, _ in self.sdk.structs[s]) else ""
        self.w("static inline size_t size_%s(const %s *h) {" % (s, s))
        self.w("    size_t n = A8(sizeof(G_%s));" % s)
        self.w("    (void)h;")
        self.out += size
        self.w("    return n;")
        self.w("}")
        self.w("static inline void h2g_%s(struct block *b, G_%s *g, const %s *h%s) {" % (s, s, s, cd))
        self.w("    (void)b;")
        key = re.sub(r"^EOS_", "", s).upper()
        latest = self.sdk.latest.get("EOS_%s_API_LATEST" % key)
        if latest and self.sdk.structs[s][0][1] == "ApiVersion":
            self.w("    if (h->ApiVersion < %s) eos_old_struct(\"%s\", h->ApiVersion);" % (latest, s))
        self.w("    *g = (G_%s){0};" % s)
        self.out += fill
        self.w("}")

    # ---- callbacks
    def callback(self, cb):
        info = base(self.sdk.callbacks[cb])
        has_result = any(f == "ResultCode" for _, f, _ in self.sdk.structs[info])
        self.w("static void EOS_CALL cb_%s(const %s *h) {" % (cb, info))
        self.w("    struct callback *r = h->ClientData;")
        self.w("    const uint32_t fn = r->fn, client_data = r->client_data;")
        if has_result:
            self.w("    trace_callback(\"%s\", (int32_t)h->ResultCode);" % info)
            self.w("    if (EOS_EResult_IsOperationComplete(h->ResultCode)) callback_free(r);")
        else:
            self.w("    trace_callback(\"%s\", -1);" % info)
        self.w("    struct block b = block_new(size_%s(h));" % info)
        self.w("    G_%s *g = block_take(&b, sizeof *g);" % info)
        self.w("    h2g_%s(&b, g, h, client_data);" % info)
        self.w("    call_guest(fn, isaac_va(g));")
        self.w("    isaac_guest_free(isaac_va(g));")
        self.w("}")

    # ---- shims
    def shim(self, name, f):
        ret, params = self.sdk.funcs[f]
        pre, args, post, slot, notify = [], [], [], 0, ""
        for t, p in params:
            cbt = t.replace("const ", "")
            arg = "isaac_arg(cpu, %d)" % slot
            if t == "EOS_NotificationId":
                pre.append("    const uint64_t id = isaac_arg(cpu, %d) | (uint64_t)isaac_arg(cpu, %d) << 32;" % (slot, slot + 1))
                args.append("id")
                post.append("    callback_remove(\"%s\", id);" % f.replace("_RemoveNotify", "_AddNotify"))
                slot += 2
                continue
            slot += 1
            if cbt in self.sdk.callbacks:
                notify = "\"%s\"" % f if ret == "EOS_NotificationId" else "NULL"
                pre.append("    struct callback *r = callback_new(%s, %s, isaac_arg(cpu, %d));" % (notify, arg, slot - 2))
                args[-1] = "r"
                args.append("r ? cb_%s : NULL" % cbt)
            elif f.endswith("_Release") and base(t) in self.sdk.structs:
                # The SDK's copy went back to it when the guest's was made.
                self.w("void %s(CpuState *restrict cpu) {" % c_ident(DLL, name))
                self.w("    if (%s) isaac_guest_free(%s);" % (arg, arg))
                self.w("    trace_call(\"%s\", -1);" % f)
                self.w("}")
                return slot * 4
            elif f.endswith("_Release"):
                args.append("(%s)handle_release(%s, %s)" % (t, self.kind(t), arg))
            elif t in self.sdk.handles:
                args.append("(%s)handle_host(%s, %s)" % (t, self.kind(t), arg))
            elif self.is_scalar(t) or t == "const uint32_t":
                args.append("(%s)%s" % (t, arg))
            elif t == "void*" and p == "ClientData":
                args.append(None)
            elif t.endswith("**"):
                s = base(t)
                pre.append("    %s *out = UNTOUCHED;" % s)
                args.append("%s ? &out : NULL" % arg)
                post += ["    if (out != UNTOUCHED) {",
                         "        uint32_t va = 0;",
                         "        if (out) {",
                         "            struct block b = block_new(size_%s(out));" % s,
                         "            G_%s *g = block_take(&b, sizeof *g);" % s,
                         "            h2g_%s(&b, g, out);" % s,
                         "            va = isaac_va(g);",
                         "            %s(out);" % self.release[s],
                         "        }",
                         "        isaac_w32(%s, va);" % arg, "    }"]
            elif t.endswith("*") and t[:-1] in self.sdk.handles:
                h = t[:-1]
                pre.append("    %s out = UNTOUCHED;" % h)
                args.append("%s ? &out : NULL" % arg)
                post.append("    if (out != UNTOUCHED) isaac_w32(%s, %s(%s, out));"
                            % (arg, "handle_acquire" if h in self.acquired else "handle_guest", self.kind(h)))
            elif t.startswith("const ") and base(t) in self.sdk.structs:
                s = base(t)
                pre += ["    %s o;" % s, "    const uint32_t o_va = %s;" % arg,
                        "    struct arena a; a.used = 0; a.big = NULL;",
                        "    if (o_va) {", "        G_%s g;" % s,
                        "        memcpy(&g, isaac_g(o_va), sizeof g);",
                        "        g2h_%s(&o, &g, &a);" % s, "    }"]
                args.append("o_va ? &o : NULL")
                post.append("    arena_free(&a);")
            elif t.endswith("*"):
                args.append("HP(%s)" % arg)
            else:
                sys.exit("no conversion for argument %s of %s" % (t, f))
        call = "%s(%s)" % (f, ", ".join(args))
        self.w("void %s(CpuState *restrict cpu) {" % c_ident(DLL, name))
        self.w("    isaac_cpu *const outer = eos_enter(cpu);")
        self.out += pre
        self.w("    %s%s;" % ("" if ret == "void" else "const %s ret = " % ret if not ret.startswith("const ")
                              else "%s ret = " % ret, call))
        self.out += post
        code = "-1"
        if ret == "EOS_EResult":
            self.w("    cpu->EAX = (uint32_t)ret;")
            code = "(int32_t)ret"
        elif ret == "EOS_NotificationId":
            self.w("    callback_id(r, ret);")
            self.w("    isaac_ret64(cpu, ret);")
        elif ret == "const char*":
            self.w("    cpu->EAX = static_string(ret);")
        elif ret in self.sdk.handles:
            self.w("    cpu->EAX = handle_guest(%s, ret);" % self.kind(ret))
        elif self.is_scalar(ret):
            self.w("    cpu->EAX = (uint32_t)ret;")
        elif ret != "void":
            sys.exit("no conversion for the result %s of %s" % (ret, f))
        if POLLED.search(f):
            self.w("    static int32_t last = INT32_MIN;")
            self.w("    trace_poll(\"%s\", %s, &last);" % (f, code))
        elif f != "EOS_EResult_ToString":
            self.w("    trace_call(\"%s\", %s);" % (f, code))
        self.w("    g_cpu = outer;")
        self.w("}")
        return slot * 4

    def w(self, line):
        self.out.append(line)

    def run(self, inc):
        for h in ["EOS_HPlatform", "EOS_HIntegratedPlatformOptionsContainer"]:
            self.used_handles.add(h)
        self.mirrors(inc)
        for s in self.order:
            if "in" in self.dirs[s]:
                self.g2h(s)
        for s in self.order:
            if "out" in self.dirs[s]:
                self.h2g(s)
        for f in self.funcs:
            for t, _ in self.sdk.funcs[f][1]:
                cb = t.replace("const ", "")
                if cb in self.sdk.callbacks and cb not in self.cbs:
                    self.cbs[cb] = 1
                    self.callback(cb)
        for n, f in zip(self.names, self.funcs):
            pops = int(n.rsplit("@", 1)[1])
            if f in MANUAL:
                continue
            if self.shim(n, f) != pops:
                sys.exit("%s: the header's arguments are not %d bytes" % (n, pops))
        head = ["/* Generated by scripts/recomp/macos/gen_eos.py. Included by mac_eos.c. */"]
        kinds = sorted(self.used_handles)
        head.append("enum { %s, K_COUNT };" % ", ".join("K_" + k for k in kinds))
        head.append("static const char *const k_kind_name[K_COUNT] = { %s };" % ", ".join('"%s"' % k for k in kinds))
        return "\n".join(head + [""] + self.out) + "\n"


def check(exe, objs):
    want = {c_ident(DLL, n) for n in imports(exe)}
    have = set()
    for line in subprocess.run(["nm", "-gU", "-m", *objs], check=True, text=True,
                               stdout=subprocess.PIPE).stdout.splitlines():
        if " weak " not in line and line.split():
            have.add(line.split()[-1][1:])
    missing = sorted(want - have)
    print("%d EOS imports, %d missing" % (len(want), len(missing)))
    for m in missing:
        print("  " + m)
    return 1 if missing or len(want) == 0 else 0


def main():
    if sys.argv[1] == "--check":
        return check(sys.argv[2], sys.argv[3:])
    exe, inc, out = sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3])
    names = imports(exe)
    text = Gen(Sdk(inc), names).run(inc)
    out.mkdir(parents=True, exist_ok=True)
    (out / "eos_shims.inc").write_text(text)
    print("eos_shims.inc: %d imports, %d written by hand" % (len(names), len(MANUAL)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
