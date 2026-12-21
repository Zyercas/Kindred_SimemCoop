"""Direct-call tree of a function (fragments included), with class/region tags.  python3 tools/calltree.py <rva> [depth]"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
idx = load_index(os.environ.get("DS2_EXE", "DarkSoulsII.exe")); md = Cs(CS_ARCH_X86, CS_MODE_64)
vt_ents = {vt: idx.vtable_entries(vt) for vt in idx.vtables}
names = {}
for vt, e in vt_ents.items():
    for i, f in enumerate(e):
        names.setdefault(f, f"{idx.vtables[vt][0].replace('.?AV','').replace('@@','')}[{i}]")
KNOWN = {0x5205d0: "leave_session", 0x2c2820: "guest_end_request", 0xa745f0: "session_create", 0xa74bd0: "session_join"}
def region(t):
    if 0x270000 <= t < 0x2b2000: return "NetSvr"
    if 0x51c000 <= t < 0x522000: return "NetSession"
    if 0xa38000 <= t < 0xa80000: return "DLNRD"
    return ""
def fragments(start):
    # all .pdata ranges whose parent is start
    out = []
    for s, e in zip(idx.func_starts, idx.func_ends):
        if abs(s - start) < 0x3000 and idx.parent_function(s) == start:
            out.append((s, e))
    return out or [idx.func_containing(start)]
def calls(start):
    res = []
    for s, e in fragments(start):
        for ins in md.disasm(bytes(idx.image[s:e]), s):
            if ins.mnemonic == "call":
                if ins.op_str.startswith("0x"):
                    res.append(int(ins.op_str, 16))
                elif "rip" not in ins.op_str:
                    res.append(ins.op_str)
    return res
def label(t):
    if isinstance(t, str): return f"virtual[{t}]"
    return f"{KNOWN.get(t) or names.get(t) or f'sub_{t:x}'}{' <'+region(t)+'>' if region(t) else ''}"
def tree(f, d, maxd, seen):
    cs = calls(f)
    for t in dict.fromkeys(cs):
        print("  " * d + "- " + label(t))
        if isinstance(t, int) and d + 1 < maxd and t not in seen and 0x260000 <= t < 0x530000:
            seen.add(t); tree(t, d + 1, maxd, seen)
f = int(sys.argv[1], 16); print(f"exe+{f:#x} {label(f)}")
tree(f, 1, int(sys.argv[2]) if len(sys.argv) > 2 else 2, set())
