#!/usr/bin/env python3
"""Generate deterministic XUIB v5 fragment scenes/BattPct.xur.

Structure (matching Project Lyra mods_xur_builder.c + stock Zune HD 4.5.114
LibraryCategory.xur XuiText and skin.xur NPTimerRightLabel):
  XuiCanvas (40 x 16)
    XuiScene (Id="scene", 40 x 16)
      XuiText (Id="battPctText", 40 x 16, Hittable=false, DisableFocus=true,
               Text omitted -> starts empty, TextColor=0xFFFFFFFF,
               DropShadowColor=0x800F0F0F, PointSize=10.0, Font="Zegoe UI",
               TextStyle=0x00000210)
"""
from __future__ import annotations
import struct
import sys
from pathlib import Path


def build_strn(strings: list[str]) -> bytes:
    out = bytearray()
    for s in strings:
        enc = s.encode("utf-16-be")
        out += struct.pack(">H", len(s))
        out += enc
    return bytes(out)


def build_data() -> bytes:
    d = bytearray()

    # 1. XuiCanvas (STRN[1], flags=0x03: props + children)
    d += struct.pack(">HB", 1, 0x03)
    d += struct.pack(">H", 2)                    # total prop count = 2
    d += struct.pack(">B4B", 0x0C, 0, 0, 0, 6)   # XuiElement: 2 props, mask Width|Height
    d += struct.pack(">ff", 40.0, 16.0)
    d += struct.pack(">B", 0x00)                 # XuiCanvas: 0 own props
    d += struct.pack(">I", 1)                    # 1 child

    # 2. XuiScene (STRN[2], flags=0x03: props + children)
    d += struct.pack(">HB", 2, 0x03)
    d += struct.pack(">H", 3)                    # total prop count = 3
    d += struct.pack(">B4B", 0x14, 0, 0, 0, 7)   # XuiElement: 3 props, mask Id|Width|Height
    d += struct.pack(">Hff", 3, 40.0, 16.0)      # Id="scene" (STRN[3])
    d += struct.pack(">BB", 0x00, 0x00)          # XuiControl(0), XuiScene(0)
    d += struct.pack(">I", 1)                    # 1 child

    # 3. XuiText (STRN[4], flags=0x01: props only, no children)
    d += struct.pack(">HB", 4, 0x01)
    d += struct.pack(">H", 10)                   # total prop count = 5 + 5
    # XuiElement: 5 props -> ((5-1)<<3)|4 = 0x24
    # mask 0x00003007: bit0=Id, bit1=Width, bit2=Height, bit12=Hittable, bit13=DisableFocus
    d += struct.pack(">BI", 0x24, 0x00003007)
    d += struct.pack(">HffBB", 5, 40.0, 16.0, 0, 1)  # Id="battPctText"(5), 40x16, Hittable=0, DisableFocus=1
    # XuiText: 5 props -> ((5-1)<<3)|2 = 0x22
    # mask 0x003E: bit1=TextColor, bit2=DropShadowColor, bit3=PointSize, bit4=Font, bit5=TextStyle
    # (bit0=Text intentionally omitted so newly created scenes start empty until populated)
    d += struct.pack(">BH", 0x22, 0x003E)
    d += struct.pack(
        ">IIfHI",
        0xFFFFFFFF,   # TextColor = opaque white
        0x800F0F0F,   # DropShadowColor = stock HUD shadow
        10.0,         # PointSize = 10pt (matches NPTimerRightLabel)
        6,            # Font = "Zegoe UI" (STRN[6])
        0x00000210,   # TextStyle = RIGHT_ALIGN | DROPSHADOW
    )
    return bytes(d)


def build_xur() -> bytes:
    strings = [
        "XuiCanvas",     # 1
        "XuiScene",      # 2
        "scene",         # 3
        "XuiText",       # 4
        "battPctText",   # 5
        "Zegoe UI",      # 6
    ]
    strn = build_strn(strings)
    data = build_data()

    sections = 2
    hdr_len = 20 + sections * 12
    strn_off = hdr_len
    data_off = strn_off + len(strn)
    file_size = data_off + len(data)

    out = bytearray()
    out += b"XUIB"
    out += struct.pack(">IIHIH", 5, 0, 0x000C, file_size, sections)
    out += b"STRN" + struct.pack(">II", strn_off, len(strn))
    out += b"DATA" + struct.pack(">II", data_off, len(data))
    out += strn
    out += data
    assert len(out) == file_size
    return bytes(out)


def main() -> int:
    if len(sys.argv) != 2:
        sys.exit(f"usage: {sys.argv[0]} <output.xur>")
    out_path = Path(sys.argv[1])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    blob = build_xur()
    out_path.write_bytes(blob)
    print(f"Wrote {out_path} ({len(blob)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
