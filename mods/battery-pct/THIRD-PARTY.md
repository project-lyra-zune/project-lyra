# Third-party code

## Project Lyra SDK

This tree links the SDK already in this repository (`sdk/include/lyra.h`, `sdk/src/lyra_client.c`) under the Project Lyra MIT license.

The IAT slot constants used to chain `XuiSceneCreateEx` come from Project Lyra's own `mods_icon_host.h`, not from a copied Microsoft disassembly listing.

## Firmware

This repository does **not** include Microsoft firmware binaries, dumps, or disassembly listings. An optional import audit can be pointed at a locally extracted 4.5.114 `coredll.dll`; see [BUILDING.md](BUILDING.md).
