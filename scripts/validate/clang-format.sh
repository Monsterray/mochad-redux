#!/usr/bin/env bash
set -euo pipefail

root="$(CDPATH='' cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$root"
formatter="${CLANG_FORMAT:-clang-format}"
command -v "$formatter" >/dev/null 2>&1 || { echo "clang-format is required" >&2; exit 127; }

# Formatting output changes between clang-format major versions, so the check
# is pinned to the major version CI installs (clang-format-18 on Ubuntu 24.04).
# Set CLANG_FORMAT_MAJOR to check with another major version on purpose.
required_major="${CLANG_FORMAT_MAJOR:-18}"
actual_major="$("$formatter" --version | sed -n 's/.*version \([0-9][0-9]*\)\..*/\1/p' | head -n 1)"
if [ "$actual_major" != "$required_major" ]; then
    echo "FAIL: clang-format version mismatch: $formatter is major version ${actual_major:-unknown}, expected $required_major." >&2
    echo "Install clang-format-$required_major and set CLANG_FORMAT, or set CLANG_FORMAT_MAJOR=${actual_major:-N} to override." >&2
    exit 65
fi

files="$(git ls-files '*.[ch]' | grep -v -F -f .clang-format-ignore || true)"
[ -n "$files" ] || exit 0
while IFS= read -r file; do
    "$formatter" --dry-run --Werror "$file"
done <<EOF
$files
EOF
