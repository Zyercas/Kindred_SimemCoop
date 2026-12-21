"""Index of DarkSoulsII.exe for static analysis: sections, function ranges (.pdata),
RTTI classes -> vtables, and RIP-relative code references. Built once, cached as a pickle.

Usage (from another script):  idx = load_index("/home/claude/re/DarkSoulsII.exe")
"""
import bisect
import os
import pickle
import re
import struct
import sys

import pefile

CACHE_VERSION = 4


class Index:
    def __init__(self, path):
        self.path = path
        pe = pefile.PE(path, fast_load=True)
        self.base = pe.OPTIONAL_HEADER.ImageBase
        self.image = pe.get_memory_mapped_image()  # bytes laid out by RVA
        self.sections = []
        for s in pe.sections:
            name = s.Name.rstrip(b"\0").decode(errors="replace")
            self.sections.append((name, s.VirtualAddress, s.VirtualAddress + max(s.Misc_VirtualSize, s.SizeOfRawData),
                                  s.Characteristics))
        self.code_ranges = [(a, b) for n, a, b, c in self.sections if c & 0x20000000]  # executable
        self._build_functions(pe)
        self._build_rtti()
        self._build_code_refs()

    # ---------- helpers
    def u32(self, rva):
        return struct.unpack_from("<I", self.image, rva)[0]

    def u64(self, rva):
        return struct.unpack_from("<Q", self.image, rva)[0]

    def is_code(self, rva):
        return any(a <= rva < b for a, b in self.code_ranges)

    def section_of(self, rva):
        for n, a, b, c in self.sections:
            if a <= rva < b:
                return n
        return None

    def va(self, rva):
        return self.base + rva

    # ---------- functions from .pdata (x64 unwind table)
    def _build_functions(self, pe):
        pdata = next(s for s in pe.sections if s.Name.startswith(b".pdata"))
        raw = self.image[pdata.VirtualAddress:pdata.VirtualAddress + pdata.Misc_VirtualSize]
        funcs = {}
        for off in range(0, len(raw) - 11, 12):
            begin, end, unwind = struct.unpack_from("<III", raw, off)
            if begin == 0:
                continue
            # Chained entries (UNW_FLAG_CHAININFO) belong to a parent function; keep the outermost range.
            funcs.setdefault(begin, end)
            self._unwind = getattr(self, "_unwind", {})
            self._unwind[begin] = unwind
        self.func_starts = sorted(funcs)
        self.func_ends = [funcs[s] for s in self.func_starts]

    def func_containing(self, rva):
        i = bisect.bisect_right(self.func_starts, rva) - 1
        if i >= 0 and self.func_starts[i] <= rva < self.func_ends[i]:
            return self.func_starts[i], self.func_ends[i]
        return None

    def parent_function(self, rva):
        """Start of the primary function containing rva, following UNW_FLAG_CHAININFO fragments."""
        f = self.func_containing(rva)
        if not f:
            return None
        begin = f[0]
        for _ in range(10):
            u = self._unwind.get(begin)
            if u is None:
                break
            flags, ncodes = self.image[u] >> 3, self.image[u + 2]
            if not flags & 4:
                break
            begin = struct.unpack_from("<I", self.image, u + 4 + ((ncodes + 1) & ~1) * 2)[0]
        return begin

    # ---------- RTTI
    def _build_rtti(self):
        img = self.image
        self.type_names = {}  # TypeDescriptor rva -> name
        for m in re.finditer(rb"\.\?A[VU][^\0]{1,400}?@@\0", img):
            td = m.start() - 0x10
            self.type_names[td] = m.group(0)[:-1].decode(errors="replace")
        # CompleteObjectLocators: signature 1, then ..., pTypeDescriptor, pClassDescriptor, pSelf (all RVAs)
        self.col_by_td = {}
        rdata = [(a, b) for n, a, b, c in self.sections if n == ".rdata"]
        for a, b in rdata:
            for off in range(a, b - 24, 4):
                if img[off:off + 4] != b"\x01\0\0\0":
                    continue
                td, cd, self_rva = struct.unpack_from("<III", img, off + 12)
                if self_rva == off and td in self.type_names:
                    self.col_by_td.setdefault(td, []).append((off, struct.unpack_from("<I", img, off + 4)[0]))
        # vtables: the qword before a vtable points at its COL
        col_set = {}
        for td, cols in self.col_by_td.items():
            for col, offset in cols:
                col_set[self.base + col] = (td, offset)
        self.vtables = {}  # vtable rva -> (type name, subobject offset)
        for a, b in rdata:
            for off in range(a, b - 8, 8):
                v = struct.unpack_from("<Q", img, off)[0]
                if v in col_set:
                    td, offset = col_set[v]
                    self.vtables[off + 8] = (self.type_names[td], offset)

    def vtable_entries(self, vt_rva, max_n=400):
        out = []
        rva = vt_rva
        while len(out) < max_n:
            v = self.u64(rva)
            r = v - self.base
            if not (0 <= r < len(self.image)) or not self.is_code(r):
                break
            if out and (rva in self.vtables):  # next vtable starts
                break
            out.append(r)
            rva += 8
        return out

    def vtables_of(self, name_substr):
        return [(vt, n, o) for vt, (n, o) in self.vtables.items() if name_substr in n]

    # ---------- RIP-relative references in code (lea/mov/cmp/call/jmp with [rip+disp32])
    def _build_code_refs(self):
        img = self.image
        refs = {}  # target rva -> list of instruction rvas
        # Common encodings: [REX] opcode modrm(00 reg 101) disp32
        pat = re.compile(rb"[\x48\x4c\x49\x4d]?[\x8d\x8b\x89\x3b\x39\xc7\x80\x83\x81\xff\xc6\x0f\x63]"
                         rb"[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", re.S)
        for a, b in self.code_ranges:
            chunk = img[a:b]
            for m in pat.finditer(chunk):
                ins = a + m.start()
                disp_off = ins + len(m.group(0))
                if disp_off + 4 > b:
                    continue
                disp = struct.unpack_from("<i", img, disp_off)[0]
                # Instruction length is unknown for imm forms; assume no immediate (lea/mov/cmp reg) = disp_off+4.
                tgt = disp_off + 4 + disp
                if 0 <= tgt < len(img):
                    refs.setdefault(tgt, []).append(ins)
        # Direct calls E8 rel32
        calls = {}
        for a, b in self.code_ranges:
            chunk = img[a:b]
            for m in re.finditer(rb"\xe8", chunk):
                ins = a + m.start()
                if ins + 5 > b:
                    continue
                tgt = ins + 5 + struct.unpack_from("<i", img, ins + 1)[0]
                if tgt in self._func_start_set():
                    calls.setdefault(tgt, []).append(ins)
        self.refs = refs
        self.calls = calls

    def _func_start_set(self):
        if not hasattr(self, "_fss"):
            self._fss = set(self.func_starts)
        return self._fss

    def refs_to(self, rva, window=0):
        out = []
        for t in range(rva - window, rva + window + 1):
            out += self.refs.get(t, [])
        return sorted(set(out))

    def callers_of(self, rva):
        return sorted(set(self.calls.get(rva, [])))

    def find_bytes(self, needle):
        return [m.start() for m in re.finditer(re.escape(needle), self.image)]


def load_index(path):
    cache = path + ".idx.pkl"
    if os.path.exists(cache):
        with open(cache, "rb") as f:
            ver, idx = pickle.load(f)
        if ver == CACHE_VERSION:
            return idx
    idx = Index(path)
    with open(cache, "wb") as f:
        pickle.dump((CACHE_VERSION, idx), f, protocol=4)
    return idx


if __name__ == "__main__":
    idx = load_index(sys.argv[1])
    print("functions:", len(idx.func_starts), "rtti types:", len(idx.type_names),
          "vtables:", len(idx.vtables), "ref targets:", len(idx.refs), "call targets:", len(idx.calls))
