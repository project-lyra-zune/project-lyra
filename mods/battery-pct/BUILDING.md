# Building Battery %

## Host tests

Requires `gcc`.

```sh
./tests/run_tests.sh
```

## Device binaries

Cross-compilation uses Wine, the Visual Studio 2008 ARM compiler, and OpenZDK, matching the usual Project Lyra native-mod toolchain. See Project Lyra's [BUILDING.md](https://github.com/project-lyra-zune/project-lyra/blob/main/BUILDING.md).

Required environment:

| Variable | Meaning |
| --- | --- |
| `ZUNE_TOOLCHAIN` | Directory containing `openzdk/` and `vc9/` (`cl.exe`, `link.exe`) |
| `LYRA_ROOT` | Project Lyra checkout for `modkit`. Defaults to `../..` when this directory is `mods/battery-pct` in that checkout. |

Optional:

| Variable | Meaning |
| --- | --- |
| `LYRA_SDK` | Override `$LYRA_ROOT/sdk` |
| `ZUNE_FIRMWARE_COREDLL` | Path to an extracted 4.5.114 `coredll.dll` for an import audit. If unset, the audit is skipped. |

```sh
export ZUNE_TOOLCHAIN=/path/to/toolchain
export LYRA_ROOT=/path/to/project-lyra
./build.sh
```

Output goes to `out/battery-pct/` (`battpctd.exe`, `battpct_ui.dll`, `scenes/BattPct.xur`, `manifest.json`, the `.zmod`, and `SHA256SUMS`). The Wine prefix is `out/wine`. A checked-in `scenes/BattPct.xur` is this project's generated XUIB fragment, not a firmware file; `tools/build_xur.py` can rebuild it.

## Publishing to the official feed

Device binaries must be built and left in this mod directory before `tools/publish-repo.sh` runs, same as other native feature mods.
