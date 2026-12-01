#!/usr/bin/env python3
"""Verify the CE shim and the import-free ARM PE used for AVP integration."""

import struct
import sys
from pathlib import Path


class Image:
    def __init__(self, path, *, dll=True):
        self.data = Path(path).read_bytes()
        pe, = self.read("I", 0x3c)
        assert self.data[pe:pe + 4] == b"PE\0\0"
        machine, count = self.read("HH", pe + 4)
        header_size, characteristics = self.read("HH", pe + 20)
        assert machine == 0x1c2 and bool(characteristics & 0x2000) == dll  # ARM PE
        optional = pe + 24
        assert self.read("H", optional) == (0x10b,)  # PE32
        self.entry, = self.read("I", optional + 16)
        self.base, = self.read("I", optional + 28)
        self.size, = self.read("I", optional + 56)
        self.subsystem, = self.read("H", optional + 68)
        directory_count, = self.read("I", optional + 92)
        assert directory_count == 16
        self.directories = [self.read("II", optional + 96 + i * 8) for i in range(directory_count)]
        table = optional + header_size
        self.sections = [self.read("IIII12xI", table + 40 * i + 8) for i in range(count)]

    def read(self, fields, offset):
        return struct.unpack_from("<" + fields, self.data, offset)

    def offset(self, rva, width=1, *, executable=False):
        for size, start, raw, offset, flags in self.sections:
            if start <= rva and rva + width <= start + min(size, raw):
                assert not executable or flags & 0x20000000, hex(rva)
                return offset + rva - start
        raise ValueError(f"RVA {rva:#x} has no file bytes")

    def exports(self):
        rva, _ = self.directories[0]
        table = self.offset(rva, 40)
        count, names, functions, pointers, ordinals = self.read("IIIII", table + 20)
        exports = {}
        for i in range(names):
            name, = self.read("I", self.offset(pointers + i * 4, 4))
            index, = self.read("H", self.offset(ordinals + i * 2, 2))
            assert index < count
            address, = self.read("I", self.offset(functions + index * 4, 4))
            start = self.offset(name)
            name = self.data[start:self.data.index(b"\0", start)].decode("ascii")
            self.offset(address & ~1, executable=True)
            exports[name] = address
        return exports

    def relocations(self):
        rva, length = self.directories[5]
        cursor = self.offset(rva, length)
        end = cursor + length
        addresses = set()
        while cursor < end:
            page, size = self.read("II", cursor)
            assert 8 <= size <= end - cursor and size % 4 == 0 and page % 4096 == 0
            for offset in range(cursor + 8, cursor + size, 2):
                value, = self.read("H", offset)
                if not value:
                    continue  # PE padding
                address = page + (value & 0xfff)
                assert value >> 12 == 3 and address % 4 == 0 and address not in addresses
                target, = self.read("I", self.offset(address, 4))
                self.offset((target - self.base) & ~1)
                addresses.add(address)
            cursor += size
        return addresses


def main(ce_path, avp_path):
    ce = Image(ce_path)
    assert ce.subsystem == 9 and set(ce.exports()) == {"EqInstall"}

    avp = Image(avp_path)
    assert avp.subsystem == 1
    assert all(avp.directories[i] == (0, 0) for i in (1, 9, 11, 12, 13))
    exports = avp.exports()
    assert set(exports) == {"EqAvpProcess", "EqAvpSessionBytes"}
    assert all(address % 4 == 0 for address in exports.values())
    assert avp.read("II", avp.offset(avp.entry, 8, executable=True)) == (0xe3a00001, 0xe12fff1e)
    relocations = avp.relocations()
    assert relocations
    print(f"Verified CE EqInstall and import-free A32 AVP exports, {len(relocations)} HIGHLOW relocations, "
          f"{avp.size} mapped bytes.")


if __name__ == "__main__":
    main(*sys.argv[1:])
