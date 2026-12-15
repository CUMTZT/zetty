#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
BINARY="$BUILD_DIR/zerminal"

if [ ! -x "$BINARY" ]; then
    echo "zerminal is not built yet; run $ROOT/scripts/build.sh first." >&2
    exit 1
fi

export LD_LIBRARY_PATH="$ROOT/.deps/qt5/usr/lib/x86_64-linux-gnu:$ROOT/.deps/extra/usr/lib/x86_64-linux-gnu:${LD_LIBRARY_PATH:-}"
exec "$BINARY" "$@"
