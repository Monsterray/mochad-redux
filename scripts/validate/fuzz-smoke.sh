#!/usr/bin/env bash
# Fuzz smoke test for the packet decoder and command framing.
#
# Always: build the replay driver with ASan+UBSan and run every seed in
# tests/fuzz/corpus. With MOCHAD_FUZZ_SECONDS=N (N > 0) and a clang that has
# libFuzzer, also run the fuzzer for N seconds on a copy of the corpus. Crash
# inputs go to MOCHAD_FUZZ_ARTIFACT_DIR (default: a temporary directory).
set -euo pipefail

cd "$(dirname "$0")/../.."

CC=${CC:-cc}
FUZZ_SECONDS=${MOCHAD_FUZZ_SECONDS:-0}
BUILD_DIR=$(mktemp -d "${TMPDIR:-/tmp}/mochad-fuzz.XXXXXX")
trap 'rm -rf "$BUILD_DIR"' EXIT INT HUP TERM

CFLAGS="-std=c11 -D_POSIX_C_SOURCE=200809L -DMOCHAD_TESTING -Isrc/core -Isrc/config -Isrc/net -Isrc/usb -Isrc/x10 -Itests/support -g -O1 -Wall -Wextra -Werror -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
SRCS="tests/fuzz/fuzz_protocol.c tests/support/protocol_stubs.c src/x10/decode.c src/x10/encode.c src/x10/x10state.c src/x10/mochad_event.c src/net/transport_evidence.c src/usb/x10_write.c"

echo "== mochad-redux validation: fuzz smoke =="

echo "+ replay corpus under ASan+UBSan"
# shellcheck disable=SC2086
"$CC" $CFLAGS -DMOCHAD_FUZZ_STANDALONE -fsanitize=address,undefined $SRCS \
    -o "$BUILD_DIR/fuzz_replay"
"$BUILD_DIR/fuzz_replay" tests/fuzz/corpus/*

if [ "$FUZZ_SECONDS" -gt 0 ]; then
    echo "+ libFuzzer for ${FUZZ_SECONDS}s"
    # shellcheck disable=SC2086
    if ! "$CC" $CFLAGS -fsanitize=fuzzer,address,undefined $SRCS -o "$BUILD_DIR/fuzz_run" \
        2>"$BUILD_DIR/fuzz_build.log"; then
        echo "FAIL: $CC cannot build with -fsanitize=fuzzer (use clang with libFuzzer)" >&2
        cat "$BUILD_DIR/fuzz_build.log" >&2
        exit 1
    fi
    mkdir "$BUILD_DIR/corpus"
    cp tests/fuzz/corpus/* "$BUILD_DIR/corpus/"
    artifact_dir=${MOCHAD_FUZZ_ARTIFACT_DIR:-$BUILD_DIR/artifacts}
    mkdir -p "$artifact_dir"
    "$BUILD_DIR/fuzz_run" -max_total_time="$FUZZ_SECONDS" -max_len=256 \
        -artifact_prefix="$artifact_dir/" "$BUILD_DIR/corpus"
fi

echo "PASS: fuzz smoke completed"
