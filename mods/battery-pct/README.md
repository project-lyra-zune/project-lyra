# Battery % for Zune HD (Project Lyra)

**BETA.** Shows a live battery percentage under the stock status-bar battery icon on a jailbroken [Zune HD](https://en.wikipedia.org/wiki/Zune_HD) running [Project Lyra](https://github.com/project-lyra-zune/project-lyra). The percentage is hidden while the device is charging or on AC power, so only the stock battery icon remains. While the screen is on, it also writes a once-a-minute battery log for drain comparisons. Sampling and logging stop while the display is off.

This has been tested on **one** Zune HD running firmware **4.5.114**. Treat it as experimental. Other firmware versions are untested.

Author: **JR Hari Nandha**. License: [MIT](LICENSE).

A companion live EQ mod is proposed in this same pull request as `mods/eq`.

## Install

Once this PR is merged and published to [repo.zune.moe](https://repo.zune.moe), install from **Mods → Browse** on the Zune. Until then, install from a computer with modkit:

```sh
python3 project-lyra/modkit/mod-apply.py validate path/to/battery-pct
python3 project-lyra/modkit/mod-apply.py apply --ip <device-ip> path/to/battery-pct
```

New Lyra mods start **switched off**. Open the **Mods** tab, turn on **Battery %**, then reboot with **Power + Back**. Do not use `restart-gemstone`.

After the reboot, the percentage should appear under the battery icon when the Zune is unplugged, and disappear while charging.

This mod uses **no Mods Settings rows**, so it does not consume any of Lyra's 24 shared settings slots.

## What it does

- Reads `GetSystemPowerStatusEx2` (with a fallback to `GetSystemPowerStatusEx`).
- When unplugged, draws a percentage such as `94%` under the battery icon on Now Playing, the media HUD, and the lock screen.
- When charging or on AC, the overlay is empty and only the stock icon is shown. Unplugging brings the percentage back immediately.
- If the firmware reports an unknown percentage, the mod can estimate one from battery voltage and show a trailing `~` (for example `72%~`). If there is no usable data while unplugged, it shows `--%`.
- While the screen is on, writes a rotating UTC log every 60 seconds to `\Flash2\automation\mods\battery-pct\battery.log` (and `battery.log.1` after the file grows past 256 KB). It also logs on start, when charging state jumps, and when the display turns off or on (`SCREEN off` / `SCREEN on resumed_after_s=…`). Sampling and the once-a-minute log stop while the display is off.

The logger is designed to stay light: while the screen is on it waits on a power-notification queue with a 60-second timeout, and while the screen is off it does not sample or append periodic log lines. It does not vote for a higher CPU clock, does not force the second core awake, and does not flush the log after every sample. The cost of logging once a minute has not been measured on hardware; a back-of-the-envelope estimate is well under 1% of a full discharge during playback, but treat that as an estimate only.

## Risk and recovery

This mod loads a DLL into the Zune's main interface (`gemstone`) and into `servicesd`, and adds a small XUI fragment next to the stock battery icon. If it misbehaves, the UI could hang at boot. The following recovery paths are the supported ones.

### 1. If the UI is reachable

Open **Mods → Manage Mods**, turn **Battery %** off (or delete it), then reboot with **Power + Back**.

### 2. If the shell hangs or boot-loops (Safe Mode)

Lyra counts failed boots. After **two consecutive failed boots** at normal mode, the **third boot automatically enters Safe Mode**: the platform and the Mods tab load, but feature mods including Battery % are skipped. Disable Battery % in Manage Mods there, then clear Safe Mode under **Mods → Settings → System** (`safe mode: on`). A failed Safe Mode boot demotes further to bare mode (stock shell plus an uninstall tile).

To force a reboot on the hardware, use **Power + Back**.

### 3. From a computer over Wi-Fi

If the device still answers on Lyra's Wi-Fi port (1337), you can remove `"battery-pct"` from the enabled-mod list and reboot.

Project Lyra's `mod-apply.py` has no uninstall command. Use the read/write file tools from a Project Lyra checkout:

```sh
python3 project-lyra/tools/general/lyra-read-file.py --ip <device-ip>   "\flash2\automation\mods\enabled.json" enabled.json

# Edit enabled.json and remove the "battery-pct" entry from the enabled list.
# The file looks like: {"version":1,"enabled":["eq","battery-pct",...]}

python3 project-lyra/tools/general/lyra-write-file.py --ip <device-ip>   enabled.json "\flash2\automation\mods\enabled.json"
```

Then reboot with **Power + Back**. To delete the mod files as well, use `lyra-rmfile.py` / `lyra-rmdir.py` from the same tools directory.

While Battery % is disabled or skipped (including in Safe Mode), the next boot composes the interface gems without `BattPct.xur`, so the extra label is not reattached.

## Changelog

- **1.0.2:** Stop sampling and logging while the screen is off, with no flush per sample. Resume immediately when the display comes back on.
- **1.0.1:** Hide the status-bar percentage while charging or on AC power, leaving the stock battery icon. Logging every 60 seconds is unchanged.

## Building from source

Host tests (no device, no toolchain):

```sh
./tests/run_tests.sh
```

A device-binary rebuild needs Wine, Visual Studio 2008 ARM, OpenZDK, and a Project Lyra checkout for modkit. Most people should use the prebuilt `.zmod` instead. Details are in [BUILDING.md](BUILDING.md).

## Third-party notices

See [THIRD-PARTY.md](THIRD-PARTY.md). This repository does not include Microsoft firmware binaries or dumps.
