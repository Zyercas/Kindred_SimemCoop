"""Summarise a jump-table state machine: for each case, the direct calls it makes (named when known).
   python3 tools/states.py <table_rva> <ncases> [scan_bytes]"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
idx = load_index(os.environ.get("DS2_EXE", "DarkSoulsII.exe")); md = Cs(CS_ARCH_X86, CS_MODE_64)
vt_ents = {vt: idx.vtable_entries(vt) for vt in idx.vtables}
names = {}
for vt, e in vt_ents.items():
    for i, f in enumerate(e):
        names.setdefault(f, f"{idx.vtables[vt][0].replace('.?AV','').replace('@@','')}[{i}]")
KNOWN = {0x5205d0: "leave_session", 0x2c2820: "guest_end_request", 0x51c670: "net_51c670"}
def nm(t):
    return KNOWN.get(t) or names.get(t) or f"sub_{t:x}"
table, n = int(sys.argv[1], 16), int(sys.argv[2]); scan = int(sys.argv[3]) if len(sys.argv) > 3 else 0x120
for i in range(n):
    tgt = struct.unpack_from("<i", idx.image, table + 4 * i)[0]
    out = []
    for ins in md.disasm(bytes(idx.image[tgt:tgt + scan]), tgt):
        if ins.mnemonic == "call":
            if ins.op_str.startswith("0x"):
                out.append(nm(int(ins.op_str, 16)))
            else:
                out.append(f"[{ins.op_str}]")
        if ins.mnemonic in ("ret", "jmp") and ins.address != tgt:
            if ins.mnemonic == "jmp" and ins.op_str.startswith("0x"):
                out.append(f"jmp->{nm(int(ins.op_str,16))}" if int(ins.op_str,16) in names or int(ins.op_str,16) in KNOWN else "jmp")
            break
    print(f"state {i:2} @exe+{tgt:#x}: {', '.join(out[:10])}")
