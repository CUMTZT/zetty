#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ZERMINAL_BUILD_DIR:-$ROOT/build}"
BUILD_TYPE="${CMAKE_BUILD_TYPE:-Release}"
JOBS="${JOBS:-4}"
OS="$(uname -s)"
QT_PREFIX="${ZERMINAL_QT_PREFIX:-}"
QT_MAJOR="${ZERMINAL_QT_MAJOR:-}"

if ! command -v cmake >/dev/null 2>&1; then
    echo "cmake was not found. Install CMake 3.16 or newer first." >&2
    exit 1
fi

generator=()
if command -v ninja >/dev/null 2>&1; then
    generator=(-G Ninja)
fi

prefix_path=""
cmake_extra=()

add_prefix() {
    local path="$1"
    if [ -z "$path" ]; then
        return
    fi
    if [ -z "$prefix_path" ]; then
        prefix_path="$path"
    else
        prefix_path="$prefix_path;$path"
    fi
}

require_brew_formula() {
    local formula="$1"
    local install_command="$2"
    if ! command -v brew >/dev/null 2>&1; then
        echo "Homebrew is required to locate $formula. Install Homebrew or provide explicit prefixes." >&2
        exit 1
    fi
    if ! brew list --versions "$formula" >/dev/null 2>&1; then
        echo "Missing Homebrew package '$formula'. Install it with:" >&2
        echo "  $install_command" >&2
        exit 1
    fi
}

find_brew_prefix() {
    local formula="$1"
    local install_command="$2"
    require_brew_formula "$formula" "$install_command"
    brew --prefix "$formula"
}

case "$OS" in
Darwin)
    if [ -z "$QT_MAJOR" ]; then
        QT_MAJOR=6
    fi
    case "$QT_MAJOR" in
    5|6) ;;
    *)
        echo "Unsupported ZERMINAL_QT_MAJOR='$QT_MAJOR' (expected 5 or 6)." >&2
        exit 1
        ;;
    esac

    if [ -z "$QT_PREFIX" ]; then
        if [ "$QT_MAJOR" = "6" ]; then
            QT_PREFIX="$(find_brew_prefix qt 'brew install qt openssl@3 libssh2 cmake ninja')"
        else
            QT_PREFIX="$(find_brew_prefix qt@5 'brew install qt@5 openssl@3 libssh2 cmake ninja')"
        fi
    fi
    if [ ! -d "$QT_PREFIX" ]; then
        echo "Qt prefix does not exist: $QT_PREFIX" >&2
        exit 1
    fi

    OPENSSL_PREFIX="${ZERMINAL_OPENSSL_PREFIX:-}"
    if [ -z "$OPENSSL_PREFIX" ]; then
        OPENSSL_PREFIX="$(find_brew_prefix openssl@3 'brew install qt openssl@3 libssh2 cmake ninja')"
    fi
    LIBSSH2_PREFIX="${ZERMINAL_LIBSSH2_PREFIX:-}"
    if [ -z "$LIBSSH2_PREFIX" ]; then
        LIBSSH2_PREFIX="$(find_brew_prefix libssh2 'brew install qt openssl@3 libssh2 cmake ninja')"
    fi
    if [ ! -d "$OPENSSL_PREFIX" ] || [ ! -d "$LIBSSH2_PREFIX" ]; then
        echo "OpenSSL or libssh2 prefix does not exist." >&2
        exit 1
    fi

    add_prefix "$QT_PREFIX"
    add_prefix "$OPENSSL_PREFIX"
    add_prefix "$LIBSSH2_PREFIX"
    cmake_extra+=(
        "-DZERMINAL_QT_MAJOR=$QT_MAJOR"
        "-DOPENSSL_ROOT_DIR=$OPENSSL_PREFIX"
    )
    if [ -n "${ZERMINAL_MACOS_ARCH:-}" ]; then
        cmake_extra+=("-DCMAKE_OSX_ARCHITECTURES=$ZERMINAL_MACOS_ARCH")
    fi
    if [ -n "${CMAKE_OSX_DEPLOYMENT_TARGET:-}" ]; then
        cmake_extra+=("-DCMAKE_OSX_DEPLOYMENT_TARGET=$CMAKE_OSX_DEPLOYMENT_TARGET")
    fi
    ;;
Linux)
    if [ -z "$QT_MAJOR" ]; then
        QT_MAJOR=5
    fi
    case "$QT_MAJOR" in
    5)
        if [ -n "$QT_PREFIX" ]; then
            add_prefix "$QT_PREFIX"
        else
            if [ ! -d "$ROOT/.deps/qt5/usr" ] || [ ! -d "$ROOT/.deps/extra/usr" ]; then
                "$ROOT/scripts/bootstrap-qt5-dev.sh"
            fi
            add_prefix "$ROOT/.deps/qt5/usr"
            add_prefix "$ROOT/.deps/extra/usr"
        fi
        cmake_extra+=("-DZERMINAL_QT_MAJOR=5")
        ;;
    6)
        if [ -n "$QT_PREFIX" ]; then
            add_prefix "$QT_PREFIX"
        fi
        cmake_extra+=("-DZERMINAL_QT_MAJOR=6")
        ;;
    *)
        echo "Unsupported ZERMINAL_QT_MAJOR='$QT_MAJOR' (expected 5 or 6)." >&2
        exit 1
        ;;
    esac
    ;;
*)
    echo "Unsupported platform: $OS. Supported platforms are Linux and macOS." >&2
    exit 1
    ;;
esac

# Preserve an explicitly configured CMake search path after the kit paths.
if [ -n "${CMAKE_PREFIX_PATH:-}" ]; then
    add_prefix "$CMAKE_PREFIX_PATH"
fi

if [ -n "${ZERMINAL_MACOS_MIN_VERSION:-}" ]; then
    cmake_extra+=("-DZERMINAL_MACOS_MIN_VERSION=$ZERMINAL_MACOS_MIN_VERSION")
fi

echo "==> configuring $BUILD_DIR ($BUILD_TYPE, Qt $QT_MAJOR)"
cmake -S "$ROOT" -B "$BUILD_DIR" "${generator[@]}" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_PREFIX_PATH="$prefix_path" \
    -DZERMINAL_BUILD_TESTS="${ZERMINAL_BUILD_TESTS:-ON}" \
    "${cmake_extra[@]}"

echo "==> building with $JOBS job(s)"
cmake --build "$BUILD_DIR" -j"$JOBS"

echo
if [ "$OS" = "Darwin" ]; then
    echo "Built: $BUILD_DIR/zerminal.app"
    echo "Run  : $ROOT/scripts/run.sh"
    echo "Test : $ROOT/scripts/test.sh"
    echo "Bundle: $ROOT/scripts/package-macos.sh"
else
    echo "Built: $BUILD_DIR/zerminal"
    echo "Run  : $ROOT/scripts/run.sh"
    echo "Test : $ROOT/scripts/test.sh"
fi
