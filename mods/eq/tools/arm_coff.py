#!/usr/bin/env python3
"""Wrap relocation-free LLVM ARMv4T assembly in the VC9 ARM/Thumb COFF format."""
import sys
from pathlib import Path

sys.dont_write_bytecode = True
from package_0_2_7 import read_veneer
from package_0_2_5 import pack, require


def main(source, output, alignment="4"):
    code, symbols = read_veneer(Path(source), thumb_entry=False)
    names = bytearray()
    records = bytearray()
    for name, value in symbols.items():
        if name.startswith("$"):
            continue
        require(value % 4 == 0 and value < len(code), "Expected an A32 symbol")
        records += pack("II", 0, 4 + len(names)) + pack("IHHBB", value, 1, 0x20, 2, 0)
        names += name.encode("ascii") + b"\0"
    require(names, "Expected at least one exported routine")
    start = 20 + 40
    header = pack("HHIIIHH", 0x1c2, 1, 0, start + len(code), len(records) // 18, 0, 0)
    flags = {"4": 0x60300020, "32": 0x60600020}[alignment]
    section = pack("8sIIIIIIHHI", b".text", 0, 0, len(code), start, 0, 0, 0, 0, flags)
    Path(output).write_bytes(header + section + code + records + pack("I", 4 + len(names)) + names)


if __name__ == "__main__":
    main(*sys.argv[1:])
