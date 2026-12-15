#!/usr/bin/env bash
# Assert that a built Linux mochad binary has the expected hardening:
# PIE, RELRO with BIND_NOW, and stack protector calls.
# Usage: scripts/validate/hardening-check.sh [path-to-mochad]
set -euo pipefail

cd "$(dirname "$0")/../.."

binary=${1:-./mochad}
failures=0

[ -x "$binary" ] || { echo "FAIL: $binary not found; build it first" >&2; exit 2; }
command -v readelf >/dev/null 2>&1 || { echo "FAIL: readelf is required" >&2; exit 127; }

check() {
    if readelf "$2" -- "$binary" | grep -E "$3" >/dev/null; then
        echo "PASS: $1"
    else
        echo "FAIL: $1" >&2
        failures=$((failures + 1))
    fi
}

check "PIE (ELF type DYN)" -h 'Type:[[:space:]]+DYN'
check "RELRO (GNU_RELRO segment)" -lW GNU_RELRO
check "BIND_NOW" -dW 'BIND_NOW|FLAGS_1.*NOW'
check "stack protector (__stack_chk_fail)" -sW __stack_chk_fail

if [ "$failures" -ne 0 ]; then
    echo "FAIL: $failures hardening check(s) failed for $binary" >&2
    exit 1
fi
echo "PASS: hardening checks completed"
