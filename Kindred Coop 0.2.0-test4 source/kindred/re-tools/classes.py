import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index
idx = load_index(os.environ.get("DS2_EXE", "DarkSoulsII.exe"))
for q in sys.argv[1:]:
    hits = [(vt, n, o) for vt, (n, o) in idx.vtables.items() if n == q or n.startswith(q)]
    if not hits:
        print(f"## {q}: no vtable"); continue
    for vt, n, o in sorted(hits):
        ents = idx.vtable_entries(vt)
        xr = idx.refs_to(vt)
        owners = sorted({idx.func_containing(r)[0] for r in xr if idx.func_containing(r)})
        print(f"## {n}  vtable exe+{vt:#x} (subobj {o:#x})  {len(ents)} methods  referenced by {len(owners)} funcs: {[hex(f) for f in owners[:8]]}")
        print("   methods:", " ".join(f"{i}:{e:#x}" for i, e in enumerate(ents[:40])))
