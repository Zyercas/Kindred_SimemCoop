"""Decompile functions of DarkSoulsII.exe by RVA with angr, using .pdata ranges to limit the CFG.
Annotates references to RTTI vtables with their class names.

  python3 tools/decomp.py 0x2b4940 [0x18d8e0 ...]
"""
import os
import logging
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index  # noqa: E402

logging.disable(logging.WARNING)
import angr  # noqa: E402

EXE = os.environ.get("DS2_EXE", "DarkSoulsII.exe")
idx = load_index(EXE)
proj = angr.Project(EXE, auto_load_libs=False, load_options={"main_opts": {"base_addr": idx.base}})


def name_for(va):
    rva = va - idx.base
    if rva in idx.vtables:
        n, o = idx.vtables[rva]
        return f"vtable:{n}" + (f"+{o:#x}" if o else "")
    return None


def decompile(rva):
    rng = idx.func_containing(rva)
    if not rng:
        return f"// no .pdata range for exe+{rva:#x}"
    s, e = rng
    va = idx.base + s
    cfg = proj.analyses.CFGFast(regions=[(va, idx.base + e)], function_starts=[va], normalize=True,
                                force_complete_scan=False, resolve_indirect_jumps=True, data_references=False)
    func = cfg.kb.functions.function(addr=va)
    if func is None:
        return f"// angr found no function at exe+{s:#x}"
    try:
        dec = proj.analyses.Decompiler(func, cfg=cfg.model)
        text = dec.codegen.text if dec.codegen else "// decompiler produced nothing"
    except Exception as ex:  # keep going on decompiler failures
        text = f"// decompile failed: {ex!r}"

    def annotate(m):
        v = int(m.group(0), 16)
        n = name_for(v)
        r = v - idx.base
        if n:
            return f"{m.group(0)} /*{n}*/"
        if 0 <= r < len(idx.image) and idx.func_containing(r) and idx.func_containing(r)[0] == r:
            return f"sub_{r:x}"
        return m.group(0)

    text = re.sub(r"0x14[0-9a-f]{7}", annotate, text)
    return f"// exe+{s:#x} .. exe+{e:#x}\n{text}"


if __name__ == "__main__":
    for a in sys.argv[1:]:
        print(decompile(int(a, 16)))
        print()
