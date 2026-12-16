#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/../.."

CC=${CC:-cc}
MOCHAD_SANITIZERS=${MOCHAD_SANITIZERS:-enabled}
BUILD_DIR=$(mktemp -d "${TMPDIR:-/tmp}/mochad-unit-tests.XXXXXX")

cleanup() {
    rm -rf "$BUILD_DIR"
}
trap cleanup EXIT INT HUP TERM

bash tests/unit/test_validator_overrides.sh "$BUILD_DIR"

CFLAGS="${CFLAGS:-} -std=c11 -D_POSIX_C_SOURCE=200809L -DMOCHAD_TESTING -Isrc/core -Isrc/config -Isrc/net -Isrc/usb -Isrc/x10 -Itests/support -Wall -Wextra -Werror -Wformat -Wformat-security -Wshadow -Wpointer-arith -Wcast-align -Wwrite-strings -Wmissing-prototypes -Wstrict-prototypes"
LDFLAGS="${LDFLAGS:-}"

case "$MOCHAD_SANITIZERS" in
    enabled)
        CFLAGS="$CFLAGS -fsanitize=address,undefined -fno-omit-frame-pointer"
        LDFLAGS="$LDFLAGS -fsanitize=address,undefined"
        ;;
    disabled)
        ;;
    *)
        echo "FAIL: MOCHAD_SANITIZERS must be enabled or disabled" >&2
        exit 64
        ;;
esac

echo "== mochad-redux validation: unit tests =="
echo "Working directory: $PWD"
echo "Sanitizers: $MOCHAD_SANITIZERS"
echo

echo "+ socket_io"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_socket_io.c src/net/socket_io.c \
    -o "$BUILD_DIR/test_socket_io" $LDFLAGS
"$BUILD_DIR/test_socket_io"

echo
echo "+ debug_log"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_debug_log.c src/core/global.c \
    -o "$BUILD_DIR/test_debug_log" $LDFLAGS
"$BUILD_DIR/test_debug_log"

echo
echo "+ sigpipe"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_sigpipe.c src/net/socket_io.c     -o "$BUILD_DIR/test_sigpipe" $LDFLAGS
"$BUILD_DIR/test_sigpipe"

echo
echo "+ config"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_config.c src/config/config.c -o "$BUILD_DIR/test_config" $LDFLAGS
"$BUILD_DIR/test_config"

echo
echo "+ mochad_event"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/golden/test_mochad_event.c src/x10/mochad_event.c \
    src/net/transport_evidence.c \
    -o "$BUILD_DIR/test_mochad_event" $LDFLAGS
"$BUILD_DIR/test_mochad_event"

echo
echo "+ x10_write"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_x10_write.c src/usb/x10_write.c src/net/transport_evidence.c \
    -o "$BUILD_DIR/test_x10_write" $LDFLAGS
"$BUILD_DIR/test_x10_write"

echo
echo "+ encode_rf"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_encode_rf.c src/x10/encode.c src/usb/x10_write.c \
    src/net/transport_evidence.c \
    -o "$BUILD_DIR/test_encode_rf" $LDFLAGS
"$BUILD_DIR/test_encode_rf"

echo
echo "+ command sockets"
# Discard unused daemon entry points so no libusb implementation is linked.
case "$(uname -s)" in
    Darwin) discard_unused=-Wl,-dead_strip ;;
    *) discard_unused=-Wl,--gc-sections ;;
esac
# The included daemon still defines help() without a parameter list.
# shellcheck disable=SC2086
"$CC" $CFLAGS -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE -Wno-strict-prototypes \
    -Itests/support -ffunction-sections -fdata-sections tests/integration/test_command_sockets.c \
    src/core/global.c src/x10/encode.c src/x10/decode.c src/x10/x10state.c src/x10/mochad_event.c \
    src/net/socket_io.c src/net/diagnostics.c src/net/transport_evidence.c src/config/config.c \
    src/usb/usb_recovery.c "$discard_unused" -o "$BUILD_DIR/test_command_sockets" $LDFLAGS
"$BUILD_DIR/test_command_sockets"

echo
echo "+ diagnostics"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_diagnostics.c src/net/diagnostics.c src/config/config.c \
    -o "$BUILD_DIR/test_diagnostics" $LDFLAGS
"$BUILD_DIR/test_diagnostics" >/dev/null
echo "PASS: diagnostics"

echo
echo "+ transport_evidence"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_transport_evidence.c src/net/transport_evidence.c \
    -o "$BUILD_DIR/test_transport_evidence" $LDFLAGS
"$BUILD_DIR/test_transport_evidence"

echo
echo "+ usb_endpoint_selection"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_usb_endpoint_selection.c src/usb/usb_endpoint_selection.c \
    -Itests/support -o "$BUILD_DIR/test_usb_endpoint_selection" $LDFLAGS
"$BUILD_DIR/test_usb_endpoint_selection"

echo
echo "+ poll_policy"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_poll_policy.c src/net/poll_policy.c \
    -o "$BUILD_DIR/test_poll_policy" $LDFLAGS
"$BUILD_DIR/test_poll_policy"

echo
echo "+ usb_recovery"
# shellcheck disable=SC2086
"$CC" $CFLAGS tests/unit/test_usb_recovery.c src/usb/usb_recovery.c \
    -o "$BUILD_DIR/test_usb_recovery" $LDFLAGS
"$BUILD_DIR/test_usb_recovery"

PROTOCOL_SRCS="tests/support/protocol_stubs.c src/x10/decode.c src/x10/encode.c src/x10/x10state.c src/x10/mochad_event.c src/net/transport_evidence.c src/usb/x10_write.c"

for name in decode encode_framing x10state; do
    echo
    echo "+ $name"
    # shellcheck disable=SC2086
    "$CC" $CFLAGS "tests/unit/test_$name.c" $PROTOCOL_SRCS -o "$BUILD_DIR/test_$name" $LDFLAGS
    "$BUILD_DIR/test_$name"
done

echo
echo "+ support_bundle"
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest tests/test_support_bundle.py

echo
echo "+ native_backup_restore"
python3 -m unittest -v tests/test_native_backup_restore.py

echo
echo "PASS: unit tests completed"
