#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
APP="$BUILD_DIR/zerminal.app"
QT_MAJOR="${ZERMINAL_QT_MAJOR:-}"

if [ -z "$QT_MAJOR" ] && [ -f "$BUILD_DIR/CMakeCache.txt" ]; then
    QT_MAJOR="$(sed -n 's/^ZERMINAL_QT_MAJOR:STRING=//p' "$BUILD_DIR/CMakeCache.txt" | head -1)"
    if [ -z "$QT_MAJOR" ]; then
        if grep -q '^Qt6_DIR:' "$BUILD_DIR/CMakeCache.txt"; then
            QT_MAJOR=6
        elif grep -q '^Qt5_DIR:' "$BUILD_DIR/CMakeCache.txt"; then
            QT_MAJOR=5
        fi
    fi
fi
QT_MAJOR="${QT_MAJOR:-6}"

if [ "$(uname -s)" != "Darwin" ]; then
    echo "This script only runs on macOS." >&2
    exit 1
fi
if [ ! -d "$APP" ]; then
    echo "zerminal.app was not found; run scripts/build.sh first." >&2
    exit 1
fi

QT_PREFIX="${ZERMINAL_QT_PREFIX:-}"
if [ -z "$QT_PREFIX" ]; then
    if ! command -v brew >/dev/null 2>&1; then
        echo "Homebrew is required or set ZERMINAL_QT_PREFIX explicitly." >&2
        exit 1
    fi
    if [ "$QT_MAJOR" = "6" ]; then
        QT_PREFIX="$(brew --prefix qt)"
    else
        QT_PREFIX="$(brew --prefix qt@5)"
    fi
fi
if [ ! -x "$QT_PREFIX/bin/macdeployqt" ]; then
    echo "macdeployqt was not found under $QT_PREFIX/bin." >&2
    exit 1
fi

echo "==> deploying Qt frameworks into $APP"
"$QT_PREFIX/bin/macdeployqt" "$APP" -always-overwrite

# Homebrew OpenSSL/libssh2 are not Qt components, so macdeployqt does not
# copy them automatically.  They need to be present on this Mac or bundled
# separately for distribution.
identity="${ZERMINAL_CODESIGN_IDENTITY:--}"
if command -v codesign >/dev/null 2>&1; then
    echo "==> codesigning $APP (identity: $identity)"
    codesign --force --deep --sign "$identity" "$APP"
fi

echo
echo "Packaged: $APP"
echo "Run     : open \"$APP\""
echo "Note    : Homebrew OpenSSL and libssh2 are not copied by macdeployqt."
echo "          See docs/MACOS.md before distributing this bundle."
