#!/bin/bash
# Cross-build EQ for Zune HD (firmware 4.5.114) with Wine, VS2008 ARM, and OpenZDK.
# All build output stays under out/. See BUILDING.md.
set -euo pipefail
MOD="$(cd "$(dirname "$0")" && pwd)"

if [[ -z "${ZUNE_TOOLCHAIN:-}" ]]; then
    echo "Set ZUNE_TOOLCHAIN to the directory that contains openzdk/ and vc9/." >&2
    exit 2
fi
if [[ -z "${LYRA_ROOT:-}" && -d "$MOD/../../sdk" && -f "$MOD/../../modkit/mod-apply.py" ]]; then
    LYRA_ROOT="$(cd "$MOD/../.." && pwd)"
fi
if [[ -z "${LYRA_ROOT:-}" ]]; then
    echo "Set LYRA_ROOT to a Project Lyra checkout (needed for modkit)." >&2
    exit 2
fi
LYRA_SDK="${LYRA_SDK:-$MOD/sdk}"
if [[ ! -f "$LYRA_SDK/src/lyra_client.c" ]]; then
    LYRA_SDK="$LYRA_ROOT/sdk"
fi
if [[ ! -f "$LYRA_SDK/src/lyra_client.c" ]]; then
    echo "Lyra SDK not found. Vendored sdk/ is missing and LYRA_ROOT/sdk is missing." >&2
    exit 2
fi

mkdir -p "$MOD/out"
BUILD="$(mktemp -d "$MOD/out/.eq-build.XXXXXX")"
trap 'rm -rf -- "$BUILD"' EXIT
export WINEPREFIX="$MOD/out/wine"
export WINEDEBUG=-all
export XDG_RUNTIME_DIR="$MOD/out/wine-runtime"
export XDG_CACHE_HOME="$MOD/out/wine-cache"
export XDG_DATA_HOME="$MOD/out/wine-data"
mkdir -p -m 700 "$XDG_RUNTIME_DIR"
export WINEDLLOVERRIDES='winemenubuilder.exe,mscoree,mshtml='
export PYTHONDONTWRITEBYTECODE=1
if [[ ! -f "$WINEPREFIX/system.reg" ]]; then
    wineboot -u
    wineserver -w
fi

wp() { winepath -w "$1"; }
export INCLUDE="$(wp "$ZUNE_TOOLCHAIN/openzdk/Include/Armv4i");$(wp "$LYRA_SDK/include")"
export LIB="$(wp "$ZUNE_TOOLCHAIN/openzdk/Lib/Armv4i")"
CL="$ZUNE_TOOLCHAIN/vc9/cl.exe"
LINK="$ZUNE_TOOLCHAIN/vc9/link.exe"
flags=(/c /nologo /W3 /O2 /QRinterwork-return /QRfpe- /GS- /Gy /Zl
       /DZUNE_HD /D_WIN32_WCE=0x0600 /DUNDER_CE /DUNICODE /D_UNICODE
       /DARM /D_ARM_ /Darm /DTHUMB /D_THUMB_)

cd "$BUILD"
mkdir package
python3 "$MOD/tools/assemble_probe.py" "$MOD/src/eq_live_copy.S" eq_live_copy.o
python3 "$MOD/tools/arm_coff.py" eq_live_copy.o eq_live_copy.obj
python3 "$MOD/tools/assemble_probe.py" "$MOD/src/eq_dsp_arm.S" eq_dsp_arm.o -DEQ_PROBE_029
python3 "$MOD/tools/arm_coff.py" eq_dsp_arm.o eq_dsp_arm.obj 32
python3 "$MOD/tools/assemble_probe.py" "$MOD/src/eq_live_entry.S" entry.o
wine "$CL" "${flags[@]}" /QRarch4T /Foeq_live_avp.obj "$(wp "$MOD/src/eq_live_avp.c")"
wine "$LINK" /nologo /DLL /SUBSYSTEM:NATIVE /MACHINE:THUMB /NODEFAULTLIB \
    /ENTRY:EqProbeAttach /EXPORT:EqProbeAttach /BASE:0x10000000 /FIXED:NO \
    /MAP:avp.map /OUT:avp.pe eq_live_avp.obj eq_live_copy.obj
python3 "$MOD/tools/package_0_2_7.py" avp.pe entry.o package/eq-live.axf eq_live_image.h

objects=(eq_dsp_arm.obj eq_live_copy.obj)
for source in "$MOD"/src/{eq_live_ce,eq_controls,eq_settings,eq_output,eq_dsp,eq_stream}.c \
              "$LYRA_SDK/src/lyra_client.c"; do
    file="$(basename "${source%.c}")"
    wine "$CL" "${flags[@]}" /QRarch5T /DEQ_AVP_A32_DSP /DEQ_PROBE_029 /I. \
        "/Fo$file.obj" "$(wp "$source")"
    objects+=("$file.obj")
done
wine "$LINK" /nologo /SUBSYSTEM:WINDOWSCE,6.00 /MACHINE:THUMB /NODEFAULTLIB \
    /ENTRY:wWinMainCRTStartup /MAP:ce.map /OUT:package/eqd.exe "${objects[@]}" coredll.lib corelibc.lib

if [[ -n "${ZUNE_FIRMWARE_MODULES:-}" ]]; then
    python3 "$MOD/tools/verify_live_ce.py" package/eqd.exe \
        "$ZUNE_FIRMWARE_MODULES" package/eq-live.axf
else
    echo "Skipping 4.5.114 import audit (set ZUNE_FIRMWARE_MODULES to enable)."
fi

cp "$MOD/manifest.json" package/
cp -r "$MOD/assets" package/
MODKIT="$LYRA_ROOT/modkit/mod-apply.py"
PYTHONPATH="$LYRA_ROOT/modkit" python3 -c 'import sys; from pathlib import Path; from modkit.manifest import Mod; from modkit.payload import deployable_files; mod = Mod.from_dir(Path(sys.argv[1])); (mod.source_dir / "eq-live.axf") in deployable_files(mod) or sys.exit("eq-live.axf missing from deployment payload")' package
python3 "$MODKIT" validate package
python3 "$MODKIT" package --no-build --out "$BUILD" package
cp "$BUILD"/*.zmod package/
(
    cd package
    find . -type f -print0 | sort -z | xargs -0 sha256sum > "$BUILD/SHA256SUMS"
    mv "$BUILD/SHA256SUMS" .
    sha256sum -c SHA256SUMS
)
install -d "$MOD/out/eq"
find "$MOD/out/eq" -maxdepth 1 -type f -name 'eq-*.zmod' -delete
cp -r package/. "$MOD/out/eq/"
cp avp.map "$MOD/out/eq-live-avp.map"
cp ce.map "$MOD/out/eqd.map"
echo "Built $MOD/out/eq/"
ls -l "$MOD/out/eq/"
