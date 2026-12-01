#!/bin/bash
set -euo pipefail
MOD="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$MOD/out"
gcc -Wall -Wextra -Werror -std=c99 -O2 -I"$MOD/src" \
    "$MOD/src/batt_core.c" "$MOD/tests/test_batt_core.c" \
    -o "$MOD/out/test_batt_core"
"$MOD/out/test_batt_core"
