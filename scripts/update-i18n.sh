#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LUPDATE="${LUPDATE:-}"
LRELEASE="${LRELEASE:-}"

if [ -z "$LUPDATE" ]; then
    if [ -x "$ROOT/.deps/qt5/usr/bin/lupdate" ]; then
        LUPDATE="$ROOT/.deps/qt5/usr/bin/lupdate"
    elif command -v lupdate >/dev/null 2>&1; then
        LUPDATE="$(command -v lupdate)"
    elif command -v lupdate-qt5 >/dev/null 2>&1; then
        LUPDATE="$(command -v lupdate-qt5)"
    else
        echo "lupdate not found. Set LUPDATE=/path/to/lupdate." >&2
        exit 1
    fi
fi

if [ -z "$LRELEASE" ]; then
    if [ -x "$ROOT/.deps/qt5/usr/bin/lrelease" ]; then
        LRELEASE="$ROOT/.deps/qt5/usr/bin/lrelease"
    elif command -v lrelease >/dev/null 2>&1; then
        LRELEASE="$(command -v lrelease)"
    elif command -v lrelease-qt5 >/dev/null 2>&1; then
        LRELEASE="$(command -v lrelease-qt5)"
    else
        echo "lrelease not found. Set LRELEASE=/path/to/lrelease." >&2
        exit 1
    fi
fi

mkdir -p "$ROOT/i18n"

echo "==> Running lupdate"
"$LUPDATE" -no-obsolete -locations relative \
    "$ROOT/src" \
    -ts "$ROOT/i18n/zetty_en_US.ts" "$ROOT/i18n/zetty_zh_TW.ts"

echo "==> Running lrelease"
"$LRELEASE" "$ROOT/i18n/zetty_en_US.ts" -qm "$ROOT/i18n/zetty_en_US.qm"
"$LRELEASE" "$ROOT/i18n/zetty_zh_TW.ts" -qm "$ROOT/i18n/zetty_zh_TW.qm"

echo "==> Updated i18n catalogs successfully."
