#!/usr/bin/env python3
"""Link the Thumb veneer and import-free ARM PE into a NVIDIA AVP AXF."""
import hashlib
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
from package_0_2_5 import ENTRY, NVIDIA_REL, STOCK, make_axf, pack, program_headers, require, unpack
from verify_payload import Image


def read_veneer(path, thumb_entry=True):
    data = path.read_bytes()
    require(data[:6] == b"\x7fELF\x01\x01" and unpack("H", data, 18) == (40,), "Expected ARM ELF32")
    offset, = unpack("I", data, 32)
    width, count, names = unpack("HHH", data, 46)
    require(width == 40, "Wrong section header width")
    sections = [unpack("10I", data, offset + i * width) for i in range(count)]

    def contents(header):
        return data[header[4]:header[4] + header[5]]

    def name(strings, start):
        return strings[start:strings.index(b"\0", start)].decode("ascii")

    strings = contents(sections[names])
    named = {name(strings, entry[0]): index for index, entry in enumerate(sections)}
    text_index = named[".text"]
    require(not any(s[1] in (4, 9) and s[7] == text_index for s in sections),
            "Veneer contains unresolved relocations")
    table = sections[named[".symtab"]]
    strings = contents(sections[table[6]])
    symbols = {name(strings, n): value for n, value, _, _, _, section
               in struct.iter_unpack("<IIIBBH", contents(table)) if section == text_index}
    if thumb_entry:
        require(symbols["eq_probe_entry"] == 1, "Entry must be Thumb at section start")
    return contents(sections[text_index]), symbols


def convert(pe, veneer, symbols):
    require(pe.subsystem == 1 and all(pe.directories[i] == (0, 0) for i in (1, 9, 11, 12, 13)),
            "AVP PE must be freestanding")
    require(pe.exports() == {"EqProbeAttach": pe.entry} and pe.entry % 4 == 0, "Expected A32 worker")
    sections = [(size, rva, raw, off, flags) for size, rva, raw, off, flags in pe.sections
                if flags in (0x60000020, 0x40000040, 0xc0000040, 0xc0000080, 0xc00000c0)
                and rva != pe.directories[3][0]]
    require(sections[0][4] == 0x60000020 and len(sections) >= 2, "Unexpected sections")
    text_size, text_rva, *_ = sections[0]
    require(ENTRY + len(veneer) <= text_rva, "Veneer would overlap worker")
    data_rva = sections[1][1]
    end = max(rva + size for size, rva, *_ in sections)

    # The lower reserve contains ordinary overruns past the 512-byte canary.
    # Use file-backed zeroes so the loader needs no separate BSS support.
    stack_top = ((end + 31) & ~31) + 4096
    load = bytearray(stack_top)
    for size, rva, raw, offset, _ in sections:
        width = min(raw, size)
        if width:
            load[rva:rva + width] = pe.data[offset:offset + width]
    load[ENTRY:ENTRY + len(veneer)] = veneer
    require(load[ENTRY:ENTRY + 4] == bytes.fromhex("7847c046"), "Unexpected interworking bytes")

    branch = ENTRY + symbols["eq_probe_worker_branch"]
    delta = ENTRY + symbols["eq_probe_stack_delta"]
    displacement = pe.entry - branch - 8
    require(displacement % 4 == 0 and -(1 << 25) <= displacement < (1 << 25),
            "Worker branch out of range")
    for site, word in ((branch, 0xeb000000 | ((displacement // 4) & 0xffffff)),
                       (delta, stack_top - delta)):
        require(unpack("I", load, site) == (0xfeedface,), "Veneer patch location mismatch")
        load[site:site + 4] = pack("I", word)

    rel_rva, rel_size = pe.directories[5]
    unwind_rva, unwind_size = pe.directories[3]
    relocations = []
    if rel_size:
        rel_data = pe.data[pe.offset(rel_rva, rel_size):][:rel_size]
        cursor = 0
        while cursor < rel_size:
            page, size = unpack("II", rel_data, cursor)
            require(8 <= size <= rel_size - cursor and size % 4 == 0 and page % 4096 == 0,
                    "Invalid relocation page")
            for index in range(cursor + 8, cursor + size, 2):
                word, = unpack("H", rel_data, index)
                if not word:
                    continue
                site = page + (word & 0xfff)
                require(word >> 12 == 3 and site % 4 == 0, "Unexpected ARM relocation")
                if unwind_rva <= site < unwind_rva + unwind_size:
                    continue
                require(text_rva <= site <= text_rva + text_size - 4, "Relocation outside worker text")
                target = unpack("I", load, site)[0] - pe.base
                require(any(rva <= (target & ~1) < rva + width for width, rva, *_ in sections),
                        f"Relocation outside image at {site:#x}: {target:#x}")
                load[site:site + 4] = pack("I", target)
                relocations.append(site)
            cursor += size
    require(len(set(relocations)) == len(relocations), "Duplicate relocation site")
    return bytes(load), data_rva, sorted(relocations)


def main(pe_path, veneer_path, axf_path, header_path):
    pe = Image(pe_path)
    if not Path(STOCK).is_file():
        raise SystemExit(
            "EQ_STOCK_AXF is not set or the file is missing.\n"
            "Rebuilding eq-live.axf needs a locally extracted Zune HD 4.5.114 "
            "nvddk_audiomixer_core.axf as an ELF format template (not shipped).\n"
            "Install the prebuilt .zmod from releases/ if you only want to use the mod."
        )
    stock = Path(STOCK).read_bytes()
    require(hashlib.sha256(stock).hexdigest() ==
            "7c44b07815f919d6149c9e2a39f870a5e911c7e75cd71eda2261d374d218f1c5",
            "Unexpected firmware AXF template (need 4.5.114 nvddk_audiomixer_core.axf)")
    load, data_rva, relocations = convert(pe, *read_veneer(Path(veneer_path)))
    axf = make_axf(stock, load, data_rva, relocations)
    (kind, offset, va, phys, size, mapped, flags, alignment), dynamic = program_headers(axf)
    require((kind, offset, va, phys, size, mapped, flags, alignment) ==
            (1, 52, 0, 0, len(load), len(load), 0xa0000007, 4)
            and unpack("I", axf, 24) == (ENTRY,) and axf[offset:offset + size] == load,
            "Incorrect NVIDIA LOAD")
    require(dynamic[0] == 2 and dynamic[1] == 52 + size and dynamic[4] == 0x7c + 8 * len(relocations),
            "Incorrect NVIDIA relocation trailer")
    rel_offset = dynamic[1] + 0x7c
    records = list(struct.iter_unpack("<II", axf[rel_offset:rel_offset + 8 * len(relocations)]))
    require(records == [(site, NVIDIA_REL) for site in relocations], "Incorrect relocation records")
    for site, _ in records:
        require(unpack("I", axf, offset + site)[0] + pe.base ==
                unpack("I", pe.data, pe.offset(site, 4))[0], "Rebase differs from PE")
    Path(axf_path).write_bytes(axf)
    digest = ", ".join(f"0x{value:02x}" for value in hashlib.sha256(axf).digest())
    embedded = "\n".join("    " + ", ".join(f"0x{b:02x}" for b in axf[i:i+16]) + ","
                         for i in range(0, len(axf), 16))
    Path(header_path).write_text(
        f"#define EQ_IMAGE_SIZE {len(axf)}u\n#define EQ_IMAGE_LOAD_SIZE {size}u\n"
        f"static const eq_u8 image_digest[32] = {{{digest}}};\n"
        f"static const eq_u8 embedded_axf[EQ_IMAGE_SIZE] = {{\n{embedded}\n}};\n"
    )
    print(f"{axf_path}: {len(axf)} bytes, {len(relocations)} NVIDIA relocations, ARM worker {pe.entry:#x}")


if __name__ == "__main__":
    main(*sys.argv[1:])
