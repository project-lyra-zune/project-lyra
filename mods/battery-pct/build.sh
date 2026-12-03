#!/bin/bash
# Cross-build Battery % for Zune HD (firmware 4.5.114) with Wine, VS2008 ARM, and OpenZDK.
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
BUILD="$(mktemp -d "$MOD/out/.build.XXXXXX")"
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

export INCLUDE="$(wp "$ZUNE_TOOLCHAIN/openzdk/Include/Armv4i");$(wp "$LYRA_SDK/include");$(wp "$MOD/src")"
export LIB="$(wp "$ZUNE_TOOLCHAIN/openzdk/Lib/Armv4i")"
CL="$ZUNE_TOOLCHAIN/vc9/cl.exe"
LINK="$ZUNE_TOOLCHAIN/vc9/link.exe"

CFLAGS=(/c /nologo /W3 /O2 /QRinterwork-return /QRfpe- /GS- /Gy /Zl
        /D_CRT_SECURE_NO_DEPRECATE
        /DZUNE_HD /D_WIN32_WCE=0x0600 /DUNDER_CE /DUNICODE /D_UNICODE
        /DARM /D_ARM_ /Darm /DTHUMB /D_THUMB_)

cd "$BUILD"
mkdir -p package/scenes

echo "== Building scenes/BattPct.xur =="
python3 "$MOD/tools/build_xur.py" package/scenes/BattPct.xur
if [[ -f "$LYRA_ROOT/tools/xui/xuib-inspect.py" ]]; then
    python3 "$LYRA_ROOT/tools/xui/xuib-inspect.py" --strings package/scenes/BattPct.xur
fi
cp -f package/scenes/BattPct.xur "$MOD/out/BattPct.xur"

echo "== Compiling =="
compile() {
    local src="$1"
    local obj="$2"
    wine "$CL" "${CFLAGS[@]}" "/Fo$obj" "$(wp "$src")"
}

compile "$MOD/src/batt_core.c"       batt_core.obj
compile "$MOD/src/batt_ce_power.c"   batt_ce_power.obj
compile "$LYRA_SDK/src/lyra_client.c" lyra_client.obj

echo "== Building battpctd.exe =="
compile "$MOD/src/battpctd.c"        battpctd.obj
wine "$LINK" /nologo /SUBSYSTEM:WINDOWSCE,6.00 /MACHINE:THUMB /NODEFAULTLIB \
    /ENTRY:wWinMainCRTStartup /MAP:battpctd.map /OUT:package/battpctd.exe \
    battpctd.obj batt_core.obj batt_ce_power.obj coredll.lib corelibc.lib

echo "== Building battpct_ui.dll =="
compile "$MOD/src/battpct_ui.c"      battpct_ui.obj
wine "$LINK" /nologo /DLL /SUBSYSTEM:WINDOWSCE,6.00 /MACHINE:THUMB /NODEFAULTLIB \
    /IMPLIB:battpct_ui.lib /MAP:battpct_ui.map /OUT:package/battpct_ui.dll \
    battpct_ui.obj batt_core.obj batt_ce_power.obj lyra_client.obj coredll.lib corelibc.lib

if [[ -n "${ZUNE_FIRMWARE_COREDLL:-}" ]]; then
    python3 "$MOD/tools/verify_ce_bins.py" \
        package/battpctd.exe \
        package/battpct_ui.dll \
        "$ZUNE_FIRMWARE_COREDLL"
else
    echo "Skipping 4.5.114 coredll import audit (set ZUNE_FIRMWARE_COREDLL to enable)."
fi

cp "$MOD/manifest.json" package/
MODKIT="$LYRA_ROOT/modkit/mod-apply.py"
PYTHONPATH="$LYRA_ROOT/modkit" python3 -c '
import sys
from pathlib import Path
from modkit.manifest import Mod
from modkit.payload import deployable_files
mod = Mod.from_dir(Path(sys.argv[1]))
files = {f.relative_to(mod.source_dir).as_posix() for f in deployable_files(mod)}
expected = {"manifest.json", "battpctd.exe", "battpct_ui.dll", "scenes/BattPct.xur"}
assert expected <= files, f"Missing payload files: {expected - files} (got {files})"
print("Deployable payload verified:", sorted(files))
' package

(cd "$LYRA_ROOT" && python3 modkit/mod-apply.py validate "$BUILD/package")
(cd "$LYRA_ROOT" && python3 modkit/mod-apply.py package --no-build --out "$BUILD" "$BUILD/package")
cp "$BUILD"/*.zmod package/

(
    cd package
    find . -type f -print0 | sort -z | xargs -0 sha256sum > "$BUILD/SHA256SUMS"
    mv "$BUILD/SHA256SUMS" .
    sha256sum -c SHA256SUMS
)

rm -rf "$MOD/out/battery-pct"
install -d "$MOD/out/battery-pct"
cp -r package/. "$MOD/out/battery-pct/"
cp battpctd.map "$MOD/out/battpctd.map"
cp battpct_ui.map "$MOD/out/battpct_ui.map"
echo "Built $MOD/out/battery-pct/"
ls -l "$MOD/out/battery-pct/"
