# EQ for Zune HD (Project Lyra)

**BETA.** A live 10-band headphone EQ for stock playback on a jailbroken [Zune HD](https://en.wikipedia.org/wiki/Zune_HD) running [Project Lyra](https://github.com/project-lyra-zune/project-lyra). It processes eligible 16-bit stereo slots at 44.1 or 48 kHz; the stock mixer still owns the headphone output.

This has been tested on **one** Zune HD running firmware **4.5.114**. Treat it as experimental. Other firmware versions are untested.

Author: **JR Hari Nandha**. License: [MIT](LICENSE).

A companion Battery % mod is proposed in this same pull request as `mods/battery-pct`.

## Install

Once this PR is merged and published to [repo.zune.moe](https://repo.zune.moe), install from **Mods → Browse** on the Zune. Until then, install from a computer with modkit:

```sh
# Unpack the .zmod (it is a zip) or use the built package directory, then:
python3 project-lyra/modkit/mod-apply.py validate path/to/eq
python3 project-lyra/modkit/mod-apply.py apply --ip <device-ip> path/to/eq
```

Then enable **EQ** in **Mods → Manage Mods** if it is not already on, and reboot with **Power + Back**. Do not use `restart-gemstone`.

New Lyra mods start switched off until you enable them.

## Settings

Open **Mods → Settings → Mods**. **EQ** is the master switch. Tap a row so it reads `: on`. Other rows in the same group turn off. If the displayed suffixes still show the previous values, leave and reopen Mods Settings.

| Group | Rows | Fresh default |
| --- | --- | --- |
| Master | EQ | On |
| Preset | SM4, HD599, Loric Gentle, SM4 Crin, HD599 Crin | SM4 |
| Gain | Gain -3 dB, Gain 0 dB, Gain +3 dB | Gain 0 dB |
| Leveller | Leveller Low, Leveller Medium, Leveller High | Leveller Medium |
| Crossfeed | Crossfeed Low, Crossfeed Medium, Crossfeed High | Crossfeed Medium |
| CPU clock | CPU 600 MHz, CPU 500 MHz, CPU 400 MHz | CPU 600 MHz |
| Second core | Second core | On |

Tap the **active** preset, leveller, or crossfeed row to turn that group off. If you turn the active gain row off, the daemon turns it back on (gain cannot be left unset). Turning the active CPU row off selects 600 MHz.

**Quick Settings** has one EQ control: the master toggle. Its status shows Off, Waiting for audio, or the active preset.

The master switch bypasses EQ, crossfeed, and the leveller together. Preset Off does the same while keeping your other choices.

Lyra shows at most **24 Mods Settings rows across all mods**. This mod declares 19 rows, so it fits alongside up to five other live rows. With more than five other live rows, later EQ rows (including CPU 500, CPU 400, and Second core) can be cut off.

### CPU clock and second core

These options exist to reduce battery use during EQ playback. They apply only while audio is going through the EQ.

- **CPU 600 MHz** (default) requests the maximum clock. On the test device the firmware granted 600 MHz.
- **CPU 500 MHz** and **CPU 400 MHz** request lower **floors**. Dynamic frequency scaling can still go higher when something else needs it.
- **Second core** is a separate switch. On (default) keeps the second ARM core awake during EQ playback. Off lets it idle.

On the test device, **CPU 400 MHz** with **Second core off** played cleanly with no dropouts. 400 MHz leaves a thinner timing margin than 500 or 600, so if you hear glitches, step back up.

When the master EQ switch is off, the clock vote and second-core hold are released.

When EQ is off, or when there has been no audio for 3 seconds, the daemon goes idle: it releases those power holds and does not write the per-minute stats log. It wakes again when audio starts or you change an EQ setting. The first ~100 ms of audio after a resume may play without EQ applied.

### Presets

- **SM4** and **HD599** are general Harman-style fits for those headphones.
- **SM4 Crin** is a 10-band fit of Crinacle's Simgot SuperMix 4 measurement toward the IEF Preference 2025 (B&K 5128) target.
- **HD599 Crin** is a 10-band fit of Crinacle's Sennheiser HD 599 measurement toward the IEF Neutral (GRAS 43AG-7) target.
- **Loric Gentle** is a modest lower-mid trim and top-octave lift that leaves the Kefine Loric's sub-bass largely alone. It is not a Crinacle target.

See [PRESETS.md](PRESETS.md) for sources and attribution.

### Crossfeed and leveller

Crossfeed blends a little of each ear into the other (useful for headphones; it also narrows the soundstage). The leveller evens loudness over time; it is not crossfeed. Medium is the default for both. Tap the active row to turn that group off.

## Settings file

Choices are saved in `\Flash2\automation\mods\eq\settings.txt` (with `settings.bak` as backup). Lyra bool rows themselves are transient; the daemon writes this file. Example of the fresh defaults:

```ini
eq=1
preset=sm4
gain=0
leveller=medium
crossfeed=medium
cpu=600
second_core=1
```

Selectable preset tokens are `off`, `sm4`, `hd599`, `loric-gentle`, `sm4-crin`, and `hd599-crin`. Saved `preset=loric` falls back to `sm4`. Saved gain `auto`, `-6`, or `+6` falls back to `0`.

The engine log is `\Flash2\automation\mods\eq\eq-live.log`.

## Changelog

- **1.0.5:** Goes idle when EQ is off or there has been no audio for 3 seconds (no CPU vote, no per-minute logging). The first ~100 ms after resume may play unprocessed.
- **1.0.4:** 19 Mods Settings rows so CPU 500, CPU 400, and Second core fit under Lyra's 24-row cap. Saved Loric selections fall back to SM4; Auto, -6 dB, and +6 dB gain fall back to 0 dB.

## Building from source

Host tests (no device, no toolchain):

```sh
./tests/run.sh
```

A device-binary rebuild needs Wine, Visual Studio 2008 ARM, OpenZDK, a Project Lyra checkout (for modkit), and — to rebuild `eq-live.axf` — a locally extracted 4.5.114 `nvddk_audiomixer_core.axf` as an ELF format template. That firmware file is **not** included. Most people should use the prebuilt `.zmod` instead. Details are in [BUILDING.md](BUILDING.md).

## Third-party notices

See [THIRD-PARTY.md](THIRD-PARTY.md). This repository does not include Microsoft firmware binaries or dumps.
