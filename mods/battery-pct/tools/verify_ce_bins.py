#!/usr/bin/env python3
"""Verify battpctd.exe and battpct_ui.dll ARM PE images and COREDLL imports
against the Zune HD 4.5.114 NK coredll.dll export table."""
from __future__ import annotations
import hashlib
import struct
import sys
from pathlib import Path

COREDLL_EXP_OFF = 0x65840
COREDLL_SHA256 = "f273e3d7ea6b396159260d1e5fe31484a4677783bcc742d0f9f4ed847ee686fe"


class PeImage:
    def __init__(self, path: Path, *, dll: bool):
        self.path = path
        self.data = path.read_bytes()
        pe, = struct.unpack_from("<I", self.data, 0x3C)
        assert self.data[pe:pe + 4] == b"PE\0\0", f"{path}: bad PE signature"
        machine, count = struct.unpack_from("<HH", self.data, pe + 4)
        opt_sz, chars = struct.unpack_from("<HH", self.data, pe + 20)
        assert machine == 0x1C2, f"{path}: expected THUMB (0x1c2), got {machine:#x}"
        assert bool(chars & 0x2000) == dll, f"{path}: DLL flag mismatch"
        opt = pe + 24
        assert struct.unpack_from("<H", self.data, opt)[0] == 0x10B
        self.entry, = struct.unpack_from("<I", self.data, opt + 16)
        self.subsystem, = struct.unpack_from("<H", self.data, opt + 68)
        assert self.subsystem == 9, f"{path}: expected WINCE subsystem 9, got {self.subsystem}"
        dir_count, = struct.unpack_from("<I", self.data, opt + 92)
        assert dir_count == 16
        self.dirs = [struct.unpack_from("<II", self.data, opt + 96 + i * 8) for i in range(16)]
        sec_off = opt + opt_sz
        self.sections = [
            struct.unpack_from("<IIII12xI", self.data, sec_off + i * 40 + 8)
            for i in range(count)
        ]

    def offset(self, rva: int, width: int = 1, *, executable: bool = False) -> int:
        for vsize, vaddr, rsize, rptr, flags in self.sections:
            if vaddr <= rva and rva + width <= vaddr + min(vsize, rsize):
                if executable:
                    assert flags & 0x20000000, f"{self.path}: RVA {rva:#x} not executable"
                return rptr + (rva - vaddr)
        raise ValueError(f"{self.path}: RVA {rva:#x} out of mapped sections")

    def exports(self) -> dict[str, int]:
        rva, sz = self.dirs[0]
        if not rva:
            return {}
        t = self.offset(rva, 40)
        count, names, funcs, ptrs, ords = struct.unpack_from("<5I", self.data, t + 20)
        out: dict[str, int] = {}
        for i in range(names):
            nrva, = struct.unpack_from("<I", self.data, self.offset(ptrs + i * 4, 4))
            idx, = struct.unpack_from("<H", self.data, self.offset(ords + i * 2, 2))
            frva, = struct.unpack_from("<I", self.data, self.offset(funcs + idx * 4, 4))
            start = self.offset(nrva)
            nm = self.data[start:self.data.index(b"\0", start)].decode("ascii")
            self.offset(frva & ~1, executable=True)
            out[nm] = frva
        return out

    def coredll_imports(self) -> list[int]:
        rva, _ = self.dirs[1]
        assert rva, f"{self.path}: missing import table"
        t = self.offset(rva, 40)
        lookup, _, _, dll_rva, iat = struct.unpack_from("<5I", self.data, t)
        nm_off = self.offset(dll_rva)
        dll_name = self.data[nm_off:self.data.index(b"\0", nm_off)].decode("ascii").upper()
        assert dll_name == "COREDLL.DLL", f"{self.path}: unexpected import DLL {dll_name}"
        assert struct.unpack_from("<5I", self.data, t + 20) == (0, 0, 0, 0, 0), \
            f"{self.path}: expected only COREDLL.DLL static import"
        cur = self.offset(lookup or iat, 4)
        ordinals: list[int] = []
        while True:
            entry, = struct.unpack_from("<I", self.data, cur)
            if not entry:
                break
            assert entry >> 31, f"{self.path}: expected ordinal import, got {entry:#x}"
            ordinals.append(entry & 0x7FFFFFFF)
            cur += 4
        return ordinals


def load_coredll_exports(path: Path) -> dict[int, tuple[str | None, int]]:
    data = path.read_bytes()
    assert hashlib.sha256(data).hexdigest() == COREDLL_SHA256, "Unexpected coredll.dll hash"
    base, count, named, funcs, names, ords = struct.unpack_from("<6I", data, COREDLL_EXP_OFF + 16)
    labels: dict[int, str] = {}
    for i in range(named):
        nrva, = struct.unpack_from("<I", data, names + i * 4)
        oi, = struct.unpack_from("<H", data, ords + i * 2)
        labels[base + oi] = data[nrva:data.index(0, nrva)].decode("ascii")
    out: dict[int, tuple[str | None, int]] = {}
    for i in range(count):
        rva, = struct.unpack_from("<I", data, funcs + i * 4)
        if 0 < (rva & ~1) < len(data):
            out[base + i] = (labels.get(base + i), rva)
    return out


def verify_binary(path: Path, *, dll: bool, core: dict[int, tuple[str | None, int]],
                  expected_exports: set[str], forbidden_imports: set[str]) -> None:
    img = PeImage(path, dll=dll)
    img.offset(img.entry & ~1, executable=True)
    exps = set(img.exports().keys())
    assert exps == expected_exports, f"{path.name}: exports {exps} != {expected_exports}"
    ords = img.coredll_imports()
    names = []
    for o in ords:
        assert o in core, f"{path.name}: COREDLL ordinal {o} missing from 4.5.114 NK!"
        nm, _ = core[o]
        if nm:
            assert nm not in forbidden_imports, f"{path.name}: forbidden import {nm}"
            names.append(nm)
    print(f"OK {path.name}: THUMB PE ({len(img.data)} B), {len(ords)} COREDLL imports verified against 4.5.114 NK")
    for o in ords:
        nm, rva = core[o]
        print(f"    COREDLL ord={o:4d} rva={rva:#08x} {nm or '(ordinal-only)'}")


def main() -> int:
    if len(sys.argv) != 4:
        sys.exit(f"usage: {sys.argv[0]} <battpctd.exe> <battpct_ui.dll> <coredll.dll>")
    daemon_p, ui_p, coredll_p = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
    core = load_coredll_exports(coredll_p)
    forbidden = {"SetPowerRequirement", "PowerPolicyNotify", "DevicePowerNotify"}
    verify_binary(daemon_p, dll=False, core=core, expected_exports=set(), forbidden_imports=forbidden)
    verify_binary(ui_p, dll=True, core=core, expected_exports={"BattPctUiInstall"}, forbidden_imports=forbidden)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
