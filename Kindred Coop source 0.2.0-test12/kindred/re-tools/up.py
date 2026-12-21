"""Walk callers upward from an address, naming virtual methods by class.  python3 tools/up.py 0xa72d13 [depth]"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index
idx = load_index(os.environ.get("DS2_EXE", "DarkSoulsII.exe"))
vt_ents = {vt: idx.vtable_entries(vt) for vt in idx.vtables}
def owner(f):
    for vt, e in vt_ents.items():
        if f in e:
            return f"{idx.vtables[vt][0].replace('.?AV','').replace('@@','')}[{e.index(f)}]"
    return ""
def walk(rva, depth, maxd, seen):
    f = idx.parent_function(rva)
    if f is None or f in seen: return
    seen.add(f)
    callers = sorted({idx.parent_function(c) for c in idx.callers_of(f)} - {None})
    print(f"{'  '*depth}exe+{f:#x} {owner(f)}  ({len(callers)} callers)")
    if depth < maxd and not owner(f):
        for c in callers[:6]: walk(c, depth+1, maxd, seen)
for a in sys.argv[1:2]:
    walk(int(a,16), 0, int(sys.argv[2]) if len(sys.argv)>2 else 4, set())
