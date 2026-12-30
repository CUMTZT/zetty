#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
OUTPUT_DIR="${ZERMINAL_OUTPUT_DIR:-}"
QT_MAJOR="${ZERMINAL_QT_MAJOR:-}"
ARCH="${ZERMINAL_MACOS_ARCH:-}"
VERSION="${ZERMINAL_VERSION:-}"
CREATE_DMG="${ZERMINAL_MACOS_CREATE_DMG:-1}"
CREATE_ZIP="${ZERMINAL_MACOS_CREATE_ZIP:-0}"

usage() {
    cat <<'EOF'
Usage: scripts/package-macos.sh [options]

Options:
  --arch <arm64|x86_64|universal>  Expected app architecture (default: host arch)
  --build-dir <dir>                CMake build directory (default: ./build)
  --output-dir <dir>               Directory for .dmg/.zip outputs (default: <build-dir>/packages)
  --version <ver>                  Package version (default: CMakeLists.txt project version)
  --qt-major <5|6>                 Qt major version (default: auto-detect)
  --dmg                            Build a UDZO .dmg installer (default)
  --no-dmg                         Skip .dmg creation (deploy zerminal.app only)
  --zip                            Also create a .zip archive of zerminal.app
  -h, --help                       Show this help message
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
    --arch)
        ARCH="${2:?missing value for --arch}"
        shift 2
        ;;
    --build-dir)
        BUILD_DIR="${2:?missing value for --build-dir}"
        shift 2
        ;;
    --output-dir)
        OUTPUT_DIR="${2:?missing value for --output-dir}"
        shift 2
        ;;
    --version)
        VERSION="${2:?missing value for --version}"
        shift 2
        ;;
    --qt-major)
        QT_MAJOR="${2:?missing value for --qt-major}"
        shift 2
        ;;
    --dmg)
        CREATE_DMG=1
        shift
        ;;
    --no-dmg)
        CREATE_DMG=0
        shift
        ;;
    --zip)
        CREATE_ZIP=1
        shift
        ;;
    -h|--help)
        usage
        exit 0
        ;;
    *)
        echo "Unknown option: $1" >&2
        usage >&2
        exit 1
        ;;
    esac
done

case "$ARCH" in
"")
    host_arch="$(uname -m)"
    if [ "$host_arch" = "arm64" ] || [ "$host_arch" = "aarch64" ]; then
        ARCH="arm64"
    else
        ARCH="x86_64"
    fi
    ;;
arm64|aarch64) ARCH="arm64" ;;
x86_64|amd64|intel) ARCH="x86_64" ;;
universal|"arm64;x86_64"|"x86_64;arm64") ARCH="universal" ;;
*)
    echo "Unsupported macOS arch '$ARCH' (expected arm64, x86_64, or universal)." >&2
    exit 1
    ;;
esac

if [ -z "$VERSION" ]; then
    VERSION="$(sed -nE 's/^project\([[:space:]]*zerminal[[:space:]]+VERSION[[:space:]]+([0-9]+(\.[0-9]+)+).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
fi
if [ -z "$VERSION" ] || ! [[ "$VERSION" =~ ^[0-9]+(\.[0-9]+){1,3}$ ]]; then
    echo "Invalid or missing version '$VERSION'; pass --version explicitly." >&2
    exit 1
fi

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

SOURCE_APP="$BUILD_DIR/zerminal.app"
EXECUTABLE="$SOURCE_APP/Contents/MacOS/zerminal"
if [ ! -x "$EXECUTABLE" ]; then
    echo "zerminal.app was not found at $SOURCE_APP; run scripts/build.sh first." >&2
    exit 1
fi

# Verify binary architecture matches the requested package label.
actual_archs="$(lipo -archs "$EXECUTABLE")"
case "$ARCH" in
arm64)
    if ! printf ' %s ' "$actual_archs" | grep -q ' arm64 '; then
        echo "Expected arm64 binary in $EXECUTABLE, found: $actual_archs" >&2
        exit 1
    fi
    ;;
x86_64)
    if ! printf ' %s ' "$actual_archs" | grep -q ' x86_64 '; then
        echo "Expected x86_64 binary in $EXECUTABLE, found: $actual_archs" >&2
        exit 1
    fi
    ;;
universal)
    if ! (printf ' %s ' "$actual_archs" | grep -q ' arm64 ' \
          && printf ' %s ' "$actual_archs" | grep -q ' x86_64 '); then
        echo "Expected universal (arm64 + x86_64) binary in $EXECUTABLE, found: $actual_archs" >&2
        exit 1
    fi
    ;;
esac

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

echo "==> deploying Qt frameworks and Cocoa ($ARCH)"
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
PACKAGED_APP="$DIST/zerminal.app"
echo "Packaged app: $PACKAGED_APP ($ARCH)"

if [ "$CREATE_DMG" = "1" ] || [ "$CREATE_ZIP" = "1" ]; then
    if [ -z "$OUTPUT_DIR" ]; then
        OUTPUT_DIR="$BUILD_DIR/packages"
    fi
    mkdir -p "$OUTPUT_DIR"
    OUTPUT_DIR="$(cd "$OUTPUT_DIR" && pwd)"
fi

if [ "$CREATE_DMG" = "1" ]; then
    dmg_stage="$stage/dmg-root"
    mkdir -p "$dmg_stage"
    ditto "$PACKAGED_APP" "$dmg_stage/zerminal.app"
    ln -s /Applications "$dmg_stage/Applications"
    dmg_path="$OUTPUT_DIR/Zerminal-${VERSION}-macos-${ARCH}.dmg"
    echo "==> creating DMG: $dmg_path"
    rm -f "$dmg_path"
    hdiutil create -volname "Zerminal ${VERSION}" \
        -srcfolder "$dmg_stage" \
        -ov -format UDZO \
        "$dmg_path"
    ls -lh "$dmg_path"
    echo "Packaged DMG: $dmg_path"
fi

if [ "$CREATE_ZIP" = "1" ]; then
    zip_path="$OUTPUT_DIR/Zerminal-${VERSION}-macos-${ARCH}.zip"
    echo "==> creating ZIP: $zip_path"
    rm -f "$zip_path"
    ditto -c -k --sequesterRsrc --keepParent "$PACKAGED_APP" "$zip_path"
    ls -lh "$zip_path"
    echo "Packaged ZIP: $zip_path"
fi

echo "Run: open \"$PACKAGED_APP\""
