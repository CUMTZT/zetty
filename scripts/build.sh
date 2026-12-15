#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}"
JOBS="${JOBS:-4}"

if [ ! -d "$ROOT/.deps/qt5/usr" ] || [ ! -d "$ROOT/.deps/extra/usr" ]; then
    "$ROOT/scripts/bootstrap-qt5-dev.sh"
fi

generator=()
if command -v ninja >/dev/null 2>&1; then
    generator=(-G Ninja)
fi

echo "==> configuring $BUILD_DIR ($BUILD_TYPE)"
cmake -S "$ROOT" -B "$BUILD_DIR" "${generator[@]}" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_PREFIX_PATH="$ROOT/.deps/qt5/usr;$ROOT/.deps/extra/usr" \
    -DZERMINAL_BUILD_TESTS="${ZERMINAL_BUILD_TESTS:-ON}"

echo "==> building with $JOBS job(s)"
cmake --build "$BUILD_DIR" -j"$JOBS"

echo
echo "Built: $BUILD_DIR/zerminal"
echo "Run  : $ROOT/scripts/run.sh"
echo "Test : $ROOT/scripts/test.sh"
