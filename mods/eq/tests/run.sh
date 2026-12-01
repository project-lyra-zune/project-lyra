#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p out
build="$(mktemp -d "$PWD/out/.eq-tests.XXXXXX")"
trap 'rm -r -- "$build"' EXIT
python3 tools/gen_coefficients.py --check

cc="${CC:-gcc}"
flags=(-std=c99 -O2 -Wall -Wextra -Werror -Isrc)
core=(src/eq_dsp.c src/eq_stream.c src/eq_output.c)
"$cc" "${flags[@]}" tests/test_eq_dsp.c "${core[@]}" src/eq_presets.c -lm -o "$build/test_eq_dsp"
"$build/test_eq_dsp"
for variant in portable optimized; do
    extra=()
    if [[ "$variant" == optimized ]]; then
        extra=(-DEQ_PROBE_029)
    fi
    "$cc" "${flags[@]}" "${extra[@]}" tests/test_eq_stream_equivalence.c "${core[@]}" \
        -o "$build/test_eq_stream_equivalence"
    "$build/test_eq_stream_equivalence"
    "$cc" "${flags[@]}" "${extra[@]}" -fsanitize=undefined -fno-sanitize-recover=undefined \
        tests/test_eq_app.c "${core[@]}" src/eq_settings.c -o "$build/test_eq_app"
    "$build/test_eq_app"
done
"$cc" "${flags[@]}" tests/test_eq_live_avp.c -o "$build/test_eq_live_avp"
"$build/test_eq_live_avp"
# Compile the CE source against host declarations and discard unused platform code.
"$cc" "${flags[@]}" -Wno-unused-function -ffunction-sections -fdata-sections -Itests/wince \
    tests/test_eq_live_ce.c "${core[@]}" src/eq_settings.c -Wl,--gc-sections -o "$build/test_eq_live_ce"
"$build/test_eq_live_ce"
sdk=""
if [[ -d "$PWD/sdk/include" ]]; then
    sdk="$PWD/sdk/include"
elif [[ -n "${LYRA_SDK:-}" ]]; then
    sdk="$LYRA_SDK/include"
elif [[ -n "${LYRA_ROOT:-}" && -d "$LYRA_ROOT/sdk/include" ]]; then
    sdk="$LYRA_ROOT/sdk/include"
elif [[ -d "$PWD/../../sdk/include" ]]; then
    sdk="$PWD/../../sdk/include"
else
    echo "Cannot find the Lyra SDK. Vendored sdk/include is missing; set LYRA_SDK or LYRA_ROOT." >&2
    exit 2
fi
"$cc" "${flags[@]}" -Itests/wince -I"$sdk" tests/test_eq_controls.c \
    src/eq_controls.c src/eq_settings.c -o "$build/test_eq_controls"
"$build/test_eq_controls"
