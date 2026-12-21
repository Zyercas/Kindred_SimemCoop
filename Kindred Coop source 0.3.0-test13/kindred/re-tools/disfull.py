"""Disassemble a whole function including its split fragments, in address order, with call targets named.
   python3 tools/disfull.py <rva> [max_instructions]"""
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
KNOWN = {0x5205d0: "leave_session", 0x2c2820: "guest_end_request", 0x520450: "join_with_key", 0x51f340: "create_host_session",
         0x2c6330: "guest_factory", 0x2c5f30: "host_factory", 0x2c1620: "JoinCtrl::ctor", 0x2bc3f0: "AcceptCtrl::ctor",
         0x833320: "alloc", 0xc2c9e0: "stack_check"}
start = idx.parent_function(int(sys.argv[1], 16))
limit = int(sys.argv[2]) if len(sys.argv) > 2 else 400
frags = sorted((s, e) for s, e in zip(idx.func_starts, idx.func_ends)
               if abs(s - start) < 0x4000 and idx.parent_function(s) == start)
n = 0
for s, e in frags:
    print(f"; fragment exe+{s:#x}..{e:#x}")
    for ins in md.disasm(bytes(idx.image[s:e]), s):
        note = ""
        if ins.mnemonic == "call" and ins.op_str.startswith("0x"):
            t = int(ins.op_str, 16); note = f"  ; {KNOWN.get(t) or names.get(t) or ''}"
        if "rip +" in ins.op_str or "rip -" in ins.op_str:
            disp = int(ins.op_str.split("rip ")[1].split("]")[0].replace(" ", ""), 16)
            tgt = ins.address + ins.size + disp
            if tgt in idx.vtables: note = f"  ; &vtable {idx.vtables[tgt][0]}"
            else: note = f"  ; exe+{tgt:#x}"
        print(f"  {ins.address:#08x} {ins.mnemonic:7} {ins.op_str}{note}")
        n += 1
        if n >= limit: sys.exit()
