# Third-party code and data

## Project Lyra SDK

This tree links the SDK already in this repository (`sdk/include/lyra.h`, `sdk/src/lyra_client.c`) under the Project Lyra MIT license.

## DSP

The biquad / EQ / crossfeed / leveller code in `src/eq_dsp.c`, `src/eq_dsp_arm.S`, and `tools/gen_coefficients.py` is original to this project. Filter maths follow the well-known Robert Bristow-Johnson audio EQ cookbook. No third-party DSP library is bundled.

## Preset data

See [PRESETS.md](PRESETS.md). Derived 10-band coefficients only; no raw measurement dumps. AutoEq is MIT-licensed code (Copyright (c) 2018-2022 Jaakko Pasanen) and was used as a tool, not vendored.

## Firmware

This repository does **not** include Microsoft or NVIDIA firmware binaries, dumps, or disassembly listings. Rebuilding `eq-live.axf` from source can optionally use a locally extracted 4.5.114 `nvddk_audiomixer_core.axf` as an ELF format template; see [BUILDING.md](BUILDING.md). The prebuilt `.zmod` already contains this project's AXF image.
