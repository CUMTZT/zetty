#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"

if [ ! -f "$BUILD_DIR/CTestTestfile.cmake" ]; then
    echo "tests are not configured; run $ROOT/scripts/build.sh first." >&2
    exit 1
fi

export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"
sshd_bin="$ROOT/.deps/openssh-server/usr/sbin/sshd"
if [ -x "$sshd_bin" ]; then
    export ZERMINAL_TEST_SSHD="$sshd_bin"
fi

cd "$BUILD_DIR"
exec ctest --output-on-failure
