"""Make a unique byte signature for a function (or any code address) in DarkSoulsII.exe.
Operands that change between builds (rel32 branches/calls, RIP-relative displacements) become ??.

  python3 tools/makesig.py 0x5205d0 [0x2c2820 ...]
"""
import os
import re
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, Cs

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_index import load_index  # noqa: E402

idx = load_index(os.environ.get("DS2_EXE", "DarkSoulsII.exe"))
md = Cs(CS_ARCH_X86, CS_MODE_64)
md.detail = True
TEXT = [(a, b) for n, a, b, c in idx.sections if c & 0x20000000]


def masked_bytes(rva, max_len=96):
    out = []
    for ins in md.disasm(bytes(idx.image[rva:rva + max_len + 16]), rva):
        b = list(ins.bytes)
        mask = [False] * len(b)
        enc = ins.disp_offset, ins.disp_size, ins.imm_offset, ins.imm_size
        is_rip = "rip" in ins.op_str
        is_rel = ins.mnemonic.startswith(("call", "j")) and ins.imm_size == 4
        if is_rip and ins.disp_size == 4:
            for i in range(ins.disp_offset, ins.disp_offset + 4):
                mask[i] = True
        if is_rel:
            for i in range(ins.imm_offset, ins.imm_offset + 4):
                mask[i] = True
        out += [None if m else v for v, m in zip(b, mask)]
        if len(out) >= max_len or ins.mnemonic in ("int3",):
            break
    return out


def count(pat):
    rx = re.compile(b"".join(b"." if v is None else re.escape(bytes([v])) for v in pat), re.S)
    n = 0
    for a, b in TEXT:
        n += sum(1 for _ in rx.finditer(idx.image, a, b))
        if n > 1:
            return n
    return n


def make(rva):
    full = masked_bytes(rva)
    for n in range(8, len(full) + 1):
        pat = full[:n]
        if pat[-1] is None:
            continue
        if count(pat) == 1:
            return " ".join("??" if v is None else f"{v:02X}" for v in pat)
    return None


if __name__ == "__main__":
    for a in sys.argv[1:]:
        rva = int(a, 16)
        print(f"exe+{rva:#x}: {make(rva) or 'NOT UNIQUE within 96 bytes'}")
