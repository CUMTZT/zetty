#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
SOURCE_APP="$BUILD_DIR/zerminal.app"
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
if [ ! -x "$SOURCE_APP/Contents/MacOS/zerminal" ]; then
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

# Deploy a clean copy. macdeployqt rewrites install names, which would
# otherwise affect subsequent builds and repeated packaging.
mkdir -p "$BUILD_DIR/dist"
DIST="$(cd "$BUILD_DIR/dist" && pwd)"
stage="$(mktemp -d "$DIST/.deploy.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
APP="$stage/zerminal.app"
ditto "$SOURCE_APP" "$APP"

# The app uses Widgets, built-in PNG support and embedded fonts. Deploy only
# Cocoa to avoid pulling in unrelated PDF, SVG and virtual keyboard plugins.
plugins="$("$QT_PREFIX/bin/qmake" -query QT_INSTALL_PLUGINS)"
cocoa="$APP/Contents/PlugIns/platforms/libqcocoa.dylib"
mkdir -p "$(dirname "$cocoa")"
cp "$plugins/platforms/libqcocoa.dylib" "$cocoa"
resources="$APP/Contents/Resources"
licenses="$resources/Licenses"
mkdir -p "$licenses"
cp "$ROOT/assets/fonts/OFL.txt" "$licenses/JetBrainsMono-OFL.txt"
cp "$ROOT/assets/fonts/LineAwesome-LICENSE.md" "$licenses/LineAwesome-LICENSE.md"
cp "$ROOT/assets/icons/tabby/LICENSE" "$licenses/Tabby-Icons-LICENSE.txt"
cat > "$resources/qt.conf" <<'CONF'
[Paths]
Plugins = PlugIns
Translations = Resources/translations
CONF
translations="$("$QT_PREFIX/bin/qmake" -query QT_INSTALL_TRANSLATIONS)"
if [ -f "$translations/qtbase_zh_CN.qm" ]; then
    mkdir -p "$resources/translations"
    cp "$translations/qtbase_zh_CN.qm" "$resources/translations/"
fi

echo "==> deploying Qt frameworks and Cocoa"
"$QT_PREFIX/bin/macdeployqt" "$APP" -always-overwrite -no-plugins \
    "-executable=$cocoa" 2>&1 | tee "$stage/deploy.log"
# Some macdeployqt versions return success even for unresolved libraries.
if grep -q '^ERROR:' "$stage/deploy.log"; then
    exit 1
fi

# The SDK and Homebrew libraries can require a newer OS than Qt itself.
# Never lower a minimum explicitly selected by the packager.
plist="$APP/Contents/Info.plist"
requested="$(/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' "$plist")"
minimum="$(find "$APP/Contents" -type f \( -name '*.dylib' -o -perm -100 \) \
    -exec otool -arch all -l {} + | awk -v minimum="$requested" '
    function version(s, parts) {
        split(s, parts, /[.]/)
        return parts[1] * 10000 + parts[2] * 100 + parts[3]
    }
    $2 == "LC_VERSION_MIN_MACOSX" { legacy=1 }
    $1 == "minos" || (legacy && $1 == "version") {
        if (version($2) > version(minimum)) minimum=$2
        legacy=0
    }
    END { print minimum }')"
if [ "$minimum" != "$requested" ]; then
    echo "==> raising minimum macOS from $requested to $minimum to match bundled binaries"
    /usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $minimum" "$plist"
fi

identity="${ZERMINAL_CODESIGN_IDENTITY:--}"
echo "==> codesigning (identity: $identity)"
codesign --force --deep --sign "$identity" "$APP"
codesign --verify --deep --strict "$APP"
if [ -d "$DIST/zerminal.app" ]; then
    mv "$DIST/zerminal.app" "$stage/previous.app"
fi
if ! mv "$APP" "$DIST/zerminal.app"; then
    if [ -d "$stage/previous.app" ]; then
        mv "$stage/previous.app" "$DIST/zerminal.app"
    fi
    exit 1
fi
echo "Packaged: $DIST/zerminal.app"
echo "Run     : open \"$DIST/zerminal.app\""
