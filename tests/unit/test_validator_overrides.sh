#!/usr/bin/env bash
set -euo pipefail

# The unit runner owns and cleans this directory.
tmp=$1
cat > "$tmp/formatter" <<'SH'
#!/bin/sh
if [ "$1" = --version ]; then echo "clang-format version 99.0"; fi
SH
cat > "$tmp/compiler" <<'SH'
#!/bin/sh
set -eu
case " $* " in
    *" -fno-sanitize-recover=undefined "*) ;;
    *) exit 1 ;;
esac
while [ "$1" != -o ]; do shift; done
cat > "$2" <<'DRIVER'
#!/bin/sh
case "$0" in
    */fuzz_run) printf '%s\n' "$@" > "$MOCHAD_FUZZ_ARTIFACT_DIR/args" ;;
esac
DRIVER
chmod +x "$2"
SH
chmod +x "$tmp/formatter" "$tmp/compiler"
export CLANG_FORMAT="$tmp/formatter"
CLANG_FORMAT_MAJOR=99 scripts/validate/clang-format.sh
status=0
CLANG_FORMAT_MAJOR=18 scripts/validate/clang-format.sh 2>"$tmp/error" || status=$?
test "$status" -eq 65
grep -qF 'version 99, expected 18' "$tmp/error"

export MOCHAD_FUZZ_ARTIFACT_DIR="$tmp/crash inputs"
CC="$tmp/compiler" MOCHAD_FUZZ_SECONDS=7 scripts/validate/fuzz-smoke.sh
grep -qFx -- '-max_total_time=7' "$MOCHAD_FUZZ_ARTIFACT_DIR/args"
grep -qFx -- "-artifact_prefix=$MOCHAD_FUZZ_ARTIFACT_DIR/" "$MOCHAD_FUZZ_ARTIFACT_DIR/args"

# A short reader would leave the producer with SIGPIPE under pipefail.
cat > "$tmp/readelf" <<'SH'
#!/bin/sh
test "$2" = -- && test "$3" = "$TEST_BINARY" || exit 2
case "$1" in
    -h) echo 'Type: DYN' ;;
    -lW) echo GNU_RELRO ;;
    -dW) echo BIND_NOW ;;
    -sW) awk 'BEGIN { print "__stack_chk_fail"; for (i=0;i<50000;i++) print "symbol", i }' ;;
esac
SH
chmod +x "$tmp/readelf"
export TEST_BINARY="$tmp/daemon's binary"
cp "$tmp/formatter" "$TEST_BINARY"
PATH="$tmp:$PATH" scripts/validate/hardening-check.sh "$TEST_BINARY"
