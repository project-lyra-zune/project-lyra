#!/usr/bin/env python3
"""Package the verified 0.2.2 DSP as the 0.2.5 standalone NVIDIA AVP AXF companion.

Fixes the 0.2.4 entry-point ABI bug: libnvrm_impl.dll+0x2b014 requires the AVP
entry (called via RPC cmd 30 with r0=0 on Attach and cmd 32 with r0=1 on Detach)
to return 0 (NvSuccess), otherwise NvRmLoadLibrary immediately frees the image.
0.2.5 emits Thumb `00 20 70 47` (`movs r0, #0; bx lr`) at VA 0x4.
"""

import argparse
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
from verify_payload import Image, main as verify_pe_payloads


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "out/eq-0.2.2"
RELEASE = ROOT / "out/eq-0.2.5"

# The stock 4.5.114 mixer AXF is used only as an ELF/NVIDIA format template
# (header and dynamic-tag prefix). It is not shipped in this repository.
# Set EQ_STOCK_AXF to a locally extracted nvddk_audiomixer_core.axf to rebuild.
def stock_axf_path():
    env = os.environ.get("EQ_STOCK_AXF")
    if env:
        return Path(env)
    return ROOT / "tools/reference/nvddk_audiomixer_core.axf"

STOCK = stock_axf_path()
AXF = "eq-avp-armv4t.axf"
ENTRY = 4
DRY_ENTRY = bytes.fromhex("00 20 70 47")  # Thumb: movs r0, #0 (NvSuccess); bx lr
SECTION_NAMES = b"\0PREF_ROOT\0.shstrtab\0"
NVIDIA_REL = 0x1FD  # NVIDIA type 0xfd, one-based target segment index 1
ARTIFACTS = (
    AXF, "eqhook.dll", "manifest.json", "settings.txt", "disable",
    "assets/eq-big.png", "assets/eq.png", "LOADER-DESIGN.md",
)


def pack(fmt, *values):
    return struct.pack("<" + fmt, *values)


def unpack(fmt, data, offset=0):
    return struct.unpack_from("<" + fmt, data, offset)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def program_headers(data):
    offset, = unpack("I", data, 28)
    width, count = unpack("HH", data, 42)
    require(width == 32 and offset + width * count <= len(data), "Invalid program header table")
    return [unpack("8I", data, offset + width * index) for index in range(count)]


def dsp_from_pe(pe):
    text_size, text_rva, _, _, text_flags = pe.sections[0]
    data_size, data_rva, _, _, data_flags = pe.sections[1]
    unwind_rva, unwind_size = pe.directories[3]
    export_rva, export_size = pe.directories[0]
    require(text_flags == 0x60000020 and data_flags == 0x40000040 and
            ENTRY + len(DRY_ENTRY) <= text_rva and text_rva + text_size <= data_rva < export_rva and
            export_rva + export_size == data_rva + data_size, "Unexpected PE section layout")
    text_offset = pe.offset(text_rva, text_size, executable=True)
    data_length = export_rva - data_rva
    data_offset = pe.offset(data_rva, data_length)

    load = bytearray(export_rva)
    load[ENTRY:ENTRY + len(DRY_ENTRY)] = DRY_ENTRY
    load[text_rva:text_rva + text_size] = pe.data[text_offset:text_offset + text_size]
    load[data_rva:export_rva] = pe.data[data_offset:data_offset + data_length]
    relocations = {}
    dropped = 0
    for site in sorted(pe.relocations()):
        if unwind_rva <= site < unwind_rva + unwind_size:
            dropped += 1
            continue
        target, = unpack("I", pe.data, pe.offset(site, 4, executable=True))
        rva = target - pe.base
        require(site + 4 <= text_rva + text_size and data_rva <= rva < export_rva,
                "Unexpected DSP relocation site or target")
        load[site:site + 4] = pack("I", rva)
        relocations[site] = target

    require(len(relocations) == 2 and dropped == 20, "Unexpected PE relocation count")
    return bytes(load), data_rva, relocations


def make_axf(stock, load, data_rva, relocations):
    core_load, _, core_dynamic = program_headers(stock)
    _, load_offset, va, pa, _, _, flags, alignment = core_load
    require((load_offset, va, pa, flags, alignment) == (52, 0, 0, 0xA0000007, 4),
            "Unexpected stock LOAD")
    kind, stock_dynamic_offset, _, _, _, _, _, _ = core_dynamic
    require(kind == 2, "Unexpected stock relocation trailer")

    rel_offset, = unpack("I", stock, stock_dynamic_offset + 6 * 8 + 4)
    prefix = bytearray(stock[stock_dynamic_offset:stock_dynamic_offset + rel_offset])
    require(rel_offset == 0x7C and unpack("4I", prefix, 56)[::2] == (18, 19),
            "Unexpected stock dynamic tags")
    rel = b"".join(pack("2I", site, NVIDIA_REL) for site in relocations)
    prefix[60:64] = pack("I", len(rel))  # DT_RELSZ
    dynamic = prefix + rel

    dyn_offset = load_offset + len(load)
    strings_offset = dyn_offset + len(dynamic)
    ph_offset = (strings_offset + len(SECTION_NAMES) + 3) & ~3
    sh_offset = ph_offset + 2 * 32
    header = stock[:24] + pack("3I", ENTRY, ph_offset, sh_offset) + stock[36:42]
    header += pack("5H", 32, 2, 40, 4, 3)
    program = pack("8I", 1, load_offset, va, pa, len(load), len(load), flags, alignment)
    program += pack("8I", 2, dyn_offset, 0, 0, len(dynamic), 0, 4, 0)
    sections = bytes(40)
    sections += pack("10I", 1, 1, 6, 0, load_offset, data_rva, 0, 0, 4, 0)
    sections += pack("10I", 1, 1, 2, data_rva, load_offset + data_rva,
                     len(load) - data_rva, 0, 0, 4, 0)
    sections += pack("10I", 11, 3, 0, 0, strings_offset, len(SECTION_NAMES), 0, 0, 1, 0)
    padding = bytes(ph_offset - strings_offset - len(SECTION_NAMES))
    return header + load + dynamic + SECTION_NAMES + padding + program + sections


def verify_axf(stock, axf, pe, load, relocations):
    require(axf[:24] == stock[:24] and axf[36:42] == stock[36:42],
            "ELF identification, machine, flags or header width differ from the stock core")
    entry, = unpack("I", axf, 24)
    (kind, offset, va, pa, size, mapped, flags, align), dynamic = program_headers(axf)
    require((kind, offset, va, pa, flags, align) == (1, 52, 0, 0, 0xA0000007, 4) and
            size == mapped == len(load) and axf[offset:offset + size] == load,
            "LOAD geometry or contents differ from the package inputs")
    require(entry == ENTRY and axf[offset + entry:offset + entry + 4] == DRY_ENTRY,
            "ELF entry is not the inert NvSuccess (0) Thumb return")
    kind, dyn_offset, _, _, dyn_size, dyn_mapped, _, _ = dynamic
    require(kind == 2 and dyn_mapped == 0 and dyn_offset == offset + size and
            dyn_offset + dyn_size <= len(axf), "Invalid NVIDIA dynamic trailer")
    tags = {}
    cursor = dyn_offset
    while cursor + 8 <= dyn_offset + dyn_size:
        tag, value = unpack("II", axf, cursor)
        if tag == 0:
            break
        tags[tag] = value
        cursor += 8
    rel_offset = dyn_offset + tags[17]
    require(tags[19] == 8 and tags[18] == 8 * len(relocations) and
            rel_offset + tags[18] == dyn_offset + dyn_size, "Invalid NVIDIA relocation extent")
    seen = set()
    test_base = 0x31000000
    mapped_axf = bytearray(axf[offset:offset + size])
    for cursor in range(rel_offset, rel_offset + tags[18], tags[19]):
        site, info = unpack("II", axf, cursor)
        require(info == NVIDIA_REL and site in relocations and site not in seen and
                0 < site <= size - 4 and site % 4 == 0, "Invalid NVIDIA relocation record")
        seen.add(site)
        target, = unpack("I", axf, offset + site)
        require(0 <= target < size and target + pe.base == relocations[site],
                "NVIDIA relocation does not reproduce the PE address")
        mapped_axf[site:site + 4] = pack("I", test_base + target)

    text_size, text_rva, _, _, _ = pe.sections[0]
    text_offset = pe.offset(text_rva, text_size, executable=True)
    mapped_pe_text = bytearray(pe.data[text_offset:text_offset + text_size])
    for site, address in relocations.items():
        index = site - text_rva
        mapped_pe_text[index:index + 4] = pack("I", address + (test_base - pe.base))
    require(mapped_axf[text_rva:text_rva + text_size] == mapped_pe_text,
            "Rebased DSP text differs from the original PE")
    for name, address in pe.exports().items():
        require(0 < address <= size - 4 and address % 4 == 0 and
                axf[offset + address:offset + address + 4] ==
                pe.data[pe.offset(address):pe.offset(address) + 4], f"Invalid {name} address")
    print("Verified 0.2.5 NVIDIA ELF32 ARM, little endian, LOAD at 0x34, Thumb NvSuccess entry at VA 0x4, "
          "two DSP relocations and both A32 entry points (+0x1020, +0x102c).")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--verify-only", action="store_true", help="verify the existing release")
    args = parser.parse_args()

    stock = STOCK.read_bytes()
    require(sha(stock) == "7c44b07815f919d6149c9e2a39f870a5e911c7e75cd71eda2261d374d218f1c5",
            "Unexpected stock core identity")
    pe_path = SOURCE / "eq-avp-armv4t.pe"
    ce_path = SOURCE / "eqhook.dll"
    verify_pe_payloads(ce_path, pe_path)
    pe = Image(pe_path)
    require(sha(pe.data) == "ff97b7402ab8625c53c13130aee8ddb816f0668edde23f7c57d7bc73036db85a",
            "Unexpected DSP input identity")
    require(sha(ce_path.read_bytes()) == "cc217181a01b4e9915d0c284943c75e1305fdfc069263b04048549d668d836e0",
            "Unexpected dry CE shim identity")

    load, data_rva, relocations = dsp_from_pe(pe)
    axf = make_axf(stock, load, data_rva, relocations)
    verify_axf(stock, axf, pe, load, relocations)

    manifest = json.loads((SOURCE / "manifest.json").read_text())
    require(manifest["actions"] == [] and all(s["default"] is False for s in manifest["settings"]),
            "The staging manifest must stay dry")
    manifest.update(
        version="0.2.5",
        description="Dry staging for the 0.2.5 AVP EQ companion package (NvSuccess entry fix; unarmed).",
        changelog="Fixed AVP companion entry ABI to return NvSuccess (0) for NvRmLoadLibrary; added host-tested loader state machine and read-only Mac live-check tooling.",
    )
    files = {
        AXF: axf,
        "manifest.json": (json.dumps(manifest, indent=2) + "\n").encode(),
        "disable": b"",
        "settings.txt": b"preset=hd599\neq=0\ncrossfeed=0\nleveller=0\n",
    }
    for name in ("eqhook.dll", "assets/eq-big.png", "assets/eq.png"):
        files[name] = (SOURCE / name).read_bytes()
    files["LOADER-DESIGN.md"] = (RELEASE / "LOADER-DESIGN.md").read_bytes()
    checksums = "".join(f"{sha(files[name])}  {name}\n" for name in ARTIFACTS)
    files["SHA256SUMS"] = checksums.encode()

    require(not (RELEASE / "arm").exists(), "The release directory contains an arm flag")
    require(not (RELEASE / "host-4.5.114.txt").exists(), "Must not fabricate host-4.5.114.txt")

    for name, data in files.items():
        path = RELEASE / name
        if args.verify_only or name == "LOADER-DESIGN.md":
            require(path.read_bytes() == data, f"Release file differs from packaging inputs: {name}")
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)

    for name in ARTIFACTS + ("SHA256SUMS",):
        data = (RELEASE / name).read_bytes()
        print(f"{name:22s} {len(data):>6d}  {sha(data)}")


if __name__ == "__main__":
    main()
