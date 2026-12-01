#!/usr/bin/env python3
"""Compare the EQ daemon's static and dynamic imports to 4.5.114 NK."""
import hashlib
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
from verify_payload import Image

# The NK extractor emits the module contents at their RVAs without PE headers.
FIRMWARE = {
    "coredll.dll": (0x65840, "f273e3d7ea6b396159260d1e5fe31484a4677783bcc742d0f9f4ed847ee686fe"),
    "libnvrm.dll": (0x92c0, "980cde82aa2c21d60b3beb3137500dfada7f16a9b3bde62e5a0497e0452c0598"),
    "iphlpapi.dll": (0xc730, "8935a0d8aeda816780a72623b489dde4a1b1dbe22bdd3dbd00b0a9505da93d38"),
}

def exports(root, module):
    offset, digest = FIRMWARE[module]
    data = (root / module).read_bytes()
    assert hashlib.sha256(data).hexdigest() == digest, f"Wrong firmware module {module}"

    def read(fmt, at):
        return struct.unpack_from("<" + fmt, data, at)

    base, count, named, functions, names, ordinals = read("6I", offset + 16)
    labels = {}
    for i in range(named):
        name, = read("I", names + 4 * i)
        ordinal, = read("H", ordinals + 2 * i)
        labels[base + ordinal] = data[name:data.index(0, name)].decode("ascii")
    result = {}
    for i in range(count):
        rva, = read("I", functions + i * 4)
        if 0 < (rva & ~1) < len(data):
            result[base + i] = (labels.get(base + i), rva)
    return result


def main(path, root, axf_path):
    image = Image(path, dll=False)
    axf = axf_path.read_bytes()
    assert image.data.count(axf) == 1, "The daemon must carry its complete AXF"
    assert hashlib.sha256(axf).digest() in image.data, "The embedded AXF hash must match"
    assert image.subsystem == 9 and image.directories[0] == (0, 0)
    image.offset(image.entry & ~1, executable=True)
    assert all(image.directories[i] == (0, 0) for i in (9, 11, 13))
    rva, _ = image.directories[1]
    table = image.offset(rva, 40)
    lookup, _, _, dll, iat = image.read("5I", table)
    name = image.offset(dll)
    assert image.data[name:name + 12].upper() == b"COREDLL.DLL\0"
    assert image.read("5I", table + 20) == (0, 0, 0, 0, 0)
    core = exports(root, "coredll.dll")
    cursor = image.offset(lookup or iat, 4)
    while (entry := image.read("I", cursor)[0]):
        assert entry >> 31
        ordinal = entry & 0x7fffffff
        name, rva = core[ordinal]
        print(f"COREDLL {ordinal:4} {rva:#07x} {name or '(ordinal only)'}")
        cursor += 4

    # Check the literal UTF-16 symbols in the built DLL against the export
    # table, so the audit also detects newly added dynamic imports.
    import re
    literals = re.findall(rb"(?:[a-zA-Z0-9]\x00){4,}\x00\x00", image.data)
    dynamic = {
        name.decode("utf-16le").rstrip("\0")
        for name in literals if name.startswith("NvRm".encode("utf-16le"))
    }
    assert dynamic == {
        "NvRmOpen", "NvRmClose", "NvRmLoadLibrary", "NvRmFreeLibrary", "NvRmMemHandleCreate",
        "NvRmMemAlloc", "NvRmMemPin", "NvRmMemMap", "NvRmMemUnmap",
        "NvRmMemUnpin", "NvRmMemHandleFree", "NvRmPowerRegister",
        "NvRmPowerUnRegister", "NvRmPowerBusyHint", "NvRmDfsGetClockUtilization",
    }, dynamic
    nvrm = {name: (ord_, rva) for ord_, (name, rva) in exports(root, "libnvrm.dll").items()}
    for name in sorted(dynamic):
        ordinal, rva = nvrm[name]
        print(f"libnvrm {ordinal:4} {rva:#07x} {name}")
    ext = root.parent.parent / "v4.5-eimgfs-out" / "modules"
    assert "GetIfTable\0".encode("utf-16le") in image.data
    for ordinal, (name, rva) in exports(ext, "iphlpapi.dll").items():
        if name == "GetIfTable":
            print(f"iphlpapi {ordinal:4} {rva:#07x} {name}")
            break
    else:
        raise AssertionError("Missing optional Wi-Fi counter export GetIfTable")


if __name__ == "__main__":
    main(sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]))
