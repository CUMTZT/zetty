#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ARCH="${ZERMINAL_DEB_ARCH:-}"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-}"
OUTPUT_DIR="${ZERMINAL_OUTPUT_DIR:-}"
VERSION="${ZERMINAL_VERSION:-}"
QT_MAJOR="${ZERMINAL_QT_MAJOR:-}"
BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}"
JOBS="${JOBS:-$(command -v nproc >/dev/null 2>&1 && nproc || echo 4)}"
SKIP_BUILD=0
SKIP_TESTS=0
STRIP_BIN=1

usage() {
    cat <<'EOF'
Usage: scripts/package-deb.sh [options]

Options:
  --arch <amd64|arm64>     Target Debian architecture (aliases: x86_64, aarch64; default: host)
  --build-dir <dir>        CMake build directory (default: ./build-deb-<arch>)
  --output-dir <dir>       Directory for the .deb artifact (default: <build-dir>/packages)
  --version <ver>          Package version (default: CMakeLists.txt project version)
  --qt-major <5|6>         Qt major version (default: auto-detect)
  --build-type <type>      CMake build type (default: Release)
  --skip-build             Package an existing build directory without rebuilding
  --skip-tests             Skip running ctest during packaging
  --no-strip               Do not strip usr/bin/zerminal before packaging
  -h, --help               Show this help message

Environment variables:
  CMAKE_TOOLCHAIN_FILE     Optional CMake toolchain file for cross-compiling (e.g. amd64 -> arm64)
  CMAKE_PREFIX_PATH        Optional extra CMake prefix path(s)
  ZERMINAL_QT_PREFIX       Optional Qt install prefix
  ZERMINAL_DEB_MAINTAINER  Override Debian Maintainer field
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
    --build-type)
        BUILD_TYPE="${2:?missing value for --build-type}"
        shift 2
        ;;
    --skip-build)
        SKIP_BUILD=1
        shift
        ;;
    --skip-tests)
        SKIP_TESTS=1
        shift
        ;;
    --no-strip)
        STRIP_BIN=0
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

if [ "$(uname -s)" != "Linux" ]; then
    echo "This script only runs on Linux." >&2
    exit 1
fi
if ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "dpkg-deb is required to build .deb packages (install the dpkg package)." >&2
    exit 1
fi

HOST_ARCH="$(dpkg --print-architecture 2>/dev/null || uname -m)"
case "$HOST_ARCH" in
x86_64) HOST_ARCH="amd64" ;;
aarch64) HOST_ARCH="arm64" ;;
esac

if [ -z "$ARCH" ]; then
    ARCH="$HOST_ARCH"
fi
case "$ARCH" in
amd64|x86_64) ARCH="amd64" ;;
arm64|aarch64) ARCH="arm64" ;;
*)
    echo "Unsupported Debian arch '$ARCH' (expected amd64/x86_64 or arm64/aarch64)." >&2
    exit 1
    ;;
esac

if [ -z "$VERSION" ]; then
    VERSION="$(sed -nE 's/^project\([[:space:]]*zerminal[[:space:]]+VERSION[[:space:]]+([0-9]+(\.[0-9]+)+).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
fi
if [ -z "$VERSION" ] || ! [[ "$VERSION" =~ ^[0-9]+(\.[0-9]+){1,3}(-[A-Za-z0-9.+~]+)?$ ]]; then
    echo "Invalid or missing version '$VERSION'; pass --version explicitly." >&2
    exit 1
fi

if [ -z "$BUILD_DIR" ]; then
    BUILD_DIR="$ROOT/build-deb-$ARCH"
fi
if [ -z "$OUTPUT_DIR" ]; then
    OUTPUT_DIR="$BUILD_DIR/packages"
fi
mkdir -p "$OUTPUT_DIR"
OUTPUT_DIR="$(cd "$OUTPUT_DIR" && pwd)"

if [ "$SKIP_BUILD" -eq 0 ]; then
    cmake_args=(
        -S "$ROOT"
        -B "$BUILD_DIR"
        "-DCMAKE_BUILD_TYPE=$BUILD_TYPE"
        "-DZERMINAL_ENABLE_SANITIZERS=OFF"
        "-DZERMINAL_ENABLE_TSAN=OFF"
    )
    if command -v ninja >/dev/null 2>&1; then
        cmake_args+=(-G Ninja)
    fi
    if [ -n "$QT_MAJOR" ]; then
        cmake_args+=("-DZERMINAL_QT_MAJOR=$QT_MAJOR")
    fi
    if [ "$SKIP_TESTS" -eq 1 ]; then
        cmake_args+=("-DZERMINAL_BUILD_TESTS=OFF")
    else
        cmake_args+=("-DZERMINAL_BUILD_TESTS=ON")
    fi
    if [ -n "${CMAKE_TOOLCHAIN_FILE:-}" ]; then
        cmake_args+=("-DCMAKE_TOOLCHAIN_FILE=$CMAKE_TOOLCHAIN_FILE")
    fi
    prefix_path="${CMAKE_PREFIX_PATH:-}"
    if [ -n "${ZERMINAL_QT_PREFIX:-}" ]; then
        if [ -n "$prefix_path" ]; then
            prefix_path="${ZERMINAL_QT_PREFIX};${prefix_path}"
        else
            prefix_path="${ZERMINAL_QT_PREFIX}"
        fi
    fi
    if [ -n "$prefix_path" ]; then
        cmake_args+=("-DCMAKE_PREFIX_PATH=$prefix_path")
    fi

    echo "==> configuring ($ARCH, $BUILD_TYPE)"
    cmake "${cmake_args[@]}"
    echo "==> building ($BUILD_DIR)"
    cmake --build "$BUILD_DIR" -j"$JOBS"
    if [ "$SKIP_TESTS" -eq 0 ] && [ "$ARCH" = "$HOST_ARCH" ]; then
        echo "==> running tests"
        (cd "$BUILD_DIR" && QT_QPA_PLATFORM=offscreen ctest --output-on-failure)
    fi
fi

if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
    echo "Build directory does not look configured: $BUILD_DIR" >&2
    exit 1
fi

if [ -f "$BUILD_DIR/generated/Version.h" ]; then
    compiled_ver="$(sed -nE 's/.*ZERMINAL_VERSION_STRING "([^"]+)".*/\1/p' "$BUILD_DIR/generated/Version.h" | head -1)"
    if [ -n "$compiled_ver" ] && [ "$compiled_ver" != "$VERSION" ]; then
        echo "Warning: package version ($VERSION) differs from compiled ZERMINAL_VERSION_STRING ($compiled_ver)." >&2
        echo "         Update project(zerminal VERSION ...) in CMakeLists.txt and rebuild so the app reports $VERSION." >&2
    fi
fi

if [ -z "$QT_MAJOR" ]; then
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

stage="$(mktemp -d "$OUTPUT_DIR/.deb-stage.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
pkg_root="$stage/pkg"
mkdir -p "$pkg_root/DEBIAN"

echo "==> installing into staging tree"
cmake --install "$BUILD_DIR" --prefix "$pkg_root/usr"

bin_path="$pkg_root/usr/bin/zerminal"
if [ ! -x "$bin_path" ]; then
    echo "Missing installed binary: $bin_path" >&2
    exit 1
fi

# Verify ELF machine matches requested Debian architecture (force C locale so
# localized readelf/file output cannot bypass the check).
elf_info=""
if command -v readelf >/dev/null 2>&1; then
    elf_info="$(LC_ALL=C readelf -h "$bin_path" 2>/dev/null | grep -i 'Machine:' || true)"
elif command -v file >/dev/null 2>&1; then
    elf_info="$(LC_ALL=C file -b "$bin_path" 2>/dev/null || true)"
fi
if [ -n "$elf_info" ]; then
    case "$ARCH" in
    amd64)
        if ! echo "$elf_info" | grep -qiE 'X86-64|x86_64'; then
            echo "Expected x86_64 binary for amd64 package, got: $elf_info" >&2
            exit 1
        fi
        ;;
    arm64)
        if ! echo "$elf_info" | grep -qiE 'AArch64|aarch64|ARM aarch64'; then
            echo "Expected aarch64 binary for arm64 package, got: $elf_info" >&2
            exit 1
        fi
        ;;
    esac
fi

if [ "$STRIP_BIN" -eq 1 ]; then
    strip_tool=""
    if [ "$ARCH" = "$HOST_ARCH" ] && command -v strip >/dev/null 2>&1; then
        strip_tool="strip"
    elif [ "$ARCH" = "arm64" ] && command -v aarch64-linux-gnu-strip >/dev/null 2>&1; then
        strip_tool="aarch64-linux-gnu-strip"
    elif [ "$ARCH" = "amd64" ] && command -v x86_64-linux-gnu-strip >/dev/null 2>&1; then
        strip_tool="x86_64-linux-gnu-strip"
    fi
    if [ -n "$strip_tool" ]; then
        "$strip_tool" --strip-unneeded "$bin_path" || true
    fi
fi

# Ensure clean Unix permissions.
chmod 0755 "$pkg_root"
find "$pkg_root/usr" -type d -exec chmod 0755 {} +
find "$pkg_root/usr" -type f -exec chmod 0644 {} +
chmod 0755 "$bin_path"
chmod 0755 "$pkg_root/DEBIAN"

if command -v desktop-file-validate >/dev/null 2>&1 \
   && [ -f "$pkg_root/usr/share/applications/zerminal.desktop" ]; then
    desktop-file-validate "$pkg_root/usr/share/applications/zerminal.desktop"
fi

# Compute runtime dependencies via dpkg-shlibdeps on native builds; fall back
# to explicit Qt/OpenSSL/libssh2 package dependencies when cross-packaging.
depends=""
if [ "$ARCH" = "$HOST_ARCH" ] && command -v dpkg-shlibdeps >/dev/null 2>&1; then
    shlib_work="$stage/shlibdeps"
    mkdir -p "$shlib_work/debian"
    cat > "$shlib_work/debian/control" <<EOF
Source: zerminal
Section: utils
Priority: optional
Maintainer: ${ZERMINAL_DEB_MAINTAINER:-Zerminal Developers <noreply@zerminal.invalid>}

Package: zerminal
Architecture: ${ARCH}
Description: Modern terminal emulator
EOF
    if (cd "$shlib_work" && dpkg-shlibdeps --ignore-missing-info -O "$bin_path" > "$shlib_work/out" 2>"$shlib_work/err"); then
        depends="$(sed -n 's/^shlibs:Depends=//p' "$shlib_work/out" | head -1)"
    fi
fi
if [ -z "$depends" ]; then
    if [ "$QT_MAJOR" = "6" ]; then
        depends="libqt6core6t64 | libqt6core6, libqt6gui6t64 | libqt6gui6, libqt6widgets6t64 | libqt6widgets6, libqt6network6t64 | libqt6network6, libqt6concurrent6t64 | libqt6concurrent6, libssl3t64 | libssl3 | libssl1.1, libssh2-1t64 | libssh2-1, libc6, libstdc++6"
    else
        depends="libqt5core5a, libqt5gui5, libqt5widgets5, libqt5network5, libqt5concurrent5, libssl3 | libssl1.1, libssh2-1, libc6, libstdc++6"
    fi
fi

installed_size="$(du -sk "$pkg_root/usr" | awk '{print $1}')"
maintainer="${ZERMINAL_DEB_MAINTAINER:-Zerminal Developers <noreply@zerminal.invalid>}"

cat > "$pkg_root/DEBIAN/control" <<EOF
Package: zerminal
Version: ${VERSION}
Section: utils
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${installed_size}
Maintainer: ${maintainer}
Depends: ${depends}
Recommends: openssh-client
Description: Modern terminal emulator with split panes, SSH and encrypted vault
 Zerminal is a Qt-based desktop terminal emulator featuring a custom VT engine,
 nested split panes, OpenSSH and built-in libssh2 SSH backends, integrated SFTP,
 SSH tunnels, native proxy support, and an encrypted credential vault.
EOF
chmod 0644 "$pkg_root/DEBIAN/control"

cat > "$pkg_root/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
EOF
cat > "$pkg_root/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
EOF
chmod 0755 "$pkg_root/DEBIAN/postinst" "$pkg_root/DEBIAN/postrm"

deb_path="$OUTPUT_DIR/zerminal_${VERSION}_${ARCH}.deb"
rm -f "$deb_path"
echo "==> building Debian package: $deb_path"
if dpkg-deb --help 2>&1 | grep -q -- '--root-owner-group'; then
    dpkg-deb --root-owner-group --build "$pkg_root" "$deb_path"
elif command -v fakeroot >/dev/null 2>&1; then
    fakeroot dpkg-deb --build "$pkg_root" "$deb_path"
else
    dpkg-deb --build "$pkg_root" "$deb_path"
fi

echo "==> package metadata"
dpkg-deb -I "$deb_path"
ls -lh "$deb_path"
echo "Packaged DEB: $deb_path"
