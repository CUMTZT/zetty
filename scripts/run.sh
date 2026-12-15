#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
APP_BINARY="$BUILD_DIR/zerminal.app/Contents/MacOS/zerminal"
PLAIN_BINARY="$BUILD_DIR/zerminal"

if [ -x "$APP_BINARY" ]; then
    exec "$APP_BINARY" "$@"
fi
if [ ! -x "$PLAIN_BINARY" ]; then
    echo "zerminal is not built yet; run $ROOT/scripts/build.sh first." >&2
    exit 1
fi

if [ "$(uname -s)" = "Linux" ]; then
    # Only use the bundled Qt5/OpenSSL/libssh2 libraries when this build was
    # configured against the repository-local .deps kit.  A system or custom
    # Qt 5/6 build must not accidentally load libraries from a different kit.
    if [ -f "$BUILD_DIR/CMakeCache.txt" ] \
        && grep -q 'Qt5_DIR:.*\.deps/qt5/' "$BUILD_DIR/CMakeCache.txt"; then
        deps_libs="$ROOT/.deps/qt5/usr/lib/x86_64-linux-gnu:$ROOT/.deps/extra/usr/lib/x86_64-linux-gnu"
        export LD_LIBRARY_PATH="$deps_libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    fi
fi

exec "$PLAIN_BINARY" "$@"
