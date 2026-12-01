# Building EQ

## Host tests

Requires a C compiler (`gcc` by default) and Python 3. From `mods/eq`:

```sh
./tests/run.sh
```

This runs the DSP, settings, stream, and controller tests on the host. It does not need the ARM toolchain or a device.

The test runner looks for the Lyra SDK in `../../sdk/include` (this Project Lyra tree), or `$LYRA_SDK/include` / `$LYRA_ROOT/sdk/include`.

## Device binaries

Cross-compilation uses Wine, the Visual Studio 2008 ARM compiler, and OpenZDK, matching the usual Project Lyra native-mod toolchain. See Project Lyra's [BUILDING.md](https://github.com/project-lyra-zune/project-lyra/blob/main/BUILDING.md).

Required environment:

| Variable | Meaning |
| --- | --- |
| `ZUNE_TOOLCHAIN` | Directory containing `openzdk/` and `vc9/` (`cl.exe`, `link.exe`) |
| `LYRA_ROOT` | Project Lyra checkout for `modkit`. Defaults to `../..` when this directory is `mods/eq` in that checkout. |
| `EQ_STOCK_AXF` | Path to a locally extracted Zune HD **4.5.114** `nvddk_audiomixer_core.axf`. Used only as an ELF / NVIDIA format template when packaging `eq-live.axf`. **Not shipped in this repository.** |

Optional:

| Variable | Meaning |
| --- | --- |
| `LYRA_SDK` | Override `$LYRA_ROOT/sdk` |
| `ZUNE_FIRMWARE_MODULES` | Directory with extracted 4.5.114 `coredll.dll`, `libnvrm.dll`, and `iphlpapi.dll` for an import audit. If unset, the audit is skipped. |

```sh
export ZUNE_TOOLCHAIN=/path/to/toolchain
export LYRA_ROOT=/path/to/project-lyra
export EQ_STOCK_AXF=/path/to/nvddk_audiomixer_core.axf
./build.sh
```

Output goes to `out/eq/` (`eqd.exe`, `eq-live.axf`, `manifest.json`, icons, the `.zmod`, and `SHA256SUMS`). The Wine prefix is `out/wine`.

The stock mixer AXF is not Microsoft code that this project redistributes. The packager reads a locally extracted copy only to copy a short ELF header and NVIDIA dynamic-tag prefix into the AXF wrapper around **this project's** DSP image. The SHA-256 of the expected 4.5.114 template is `7c44b07815f919d6149c9e2a39f870a5e911c7e75cd71eda2261d374d218f1c5`.

## Publishing to the official feed

Device binaries must be built and left in this mod directory before `tools/publish-repo.sh` runs, same as other native feature mods. See the top-level BUILDING.md.
