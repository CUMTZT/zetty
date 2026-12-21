#!/usr/bin/env bash
set -euo pipefail
# Keep test-created config fixtures owner-only regardless of the caller's umask;
# OpenSSH rejects group/world-writable Include files.
umask 0022

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"

if [ ! -f "$BUILD_DIR/CTestTestfile.cmake" ]; then
    echo "tests are not configured; run $ROOT/scripts/build.sh first." >&2
    exit 1
fi

export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"
# The bundled OpenSSH server is a Linux build.  On macOS users can set
# ZERMINAL_TEST_SSHD=/usr/sbin/sshd to run the integration tests, or leave it
# unset to have those tests skip cleanly.
if [ "$(uname -s)" = "Linux" ]; then
    sshd_bin="$ROOT/.deps/openssh-server/usr/sbin/sshd"
    if [ -x "$sshd_bin" ]; then
        export ZERMINAL_TEST_SSHD="$sshd_bin"
    fi
fi

cd "$BUILD_DIR"
exec ctest --output-on-failure
