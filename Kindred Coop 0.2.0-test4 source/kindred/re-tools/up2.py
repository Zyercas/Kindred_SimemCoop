"""Walk upward through direct calls AND function-pointer (lea) references until a vtable method is hit.
   python3 tools/up2.py 0xa742c0 [depth]"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index
idx = load_index(os.environ.get("DS2_EXE", "DarkSoulsII.exe"))
vt_ents = {vt: idx.vtable_entries(vt) for vt in idx.vtables}
def owner(f):
    return ", ".join(f"{idx.vtables[vt][0].replace('.?AV','').replace('@@','')}[{e.index(f)}]" for vt, e in vt_ents.items() if f in e)
def ups(f):
    out = []
    for c in idx.callers_of(f):
        p = idx.parent_function(c)
        if p is not None: out.append(("call", p))
    for r in idx.refs_to(f):
        p = idx.parent_function(r)
        if p is not None and p != f: out.append(("ptr", p))
    return sorted(set(out), key=lambda t: t[1])
def walk(f, d, maxd, seen):
    if f in seen: return
    seen.add(f)
    o = owner(f)
    print(f"{'  '*d}exe+{f:#x} {o}")
    if o or d >= maxd: return
    for kind, p in ups(f)[:6]:
        print(f"{'  '*(d+1)}<{kind}>", end=" ")
        walk(p, d + 1, maxd, seen)
walk(idx.parent_function(int(sys.argv[1], 16)), 0, int(sys.argv[2]) if len(sys.argv) > 2 else 8, set())
