# Zerminal 打包说明

本文说明如何生成 macOS（Apple Silicon `arm64` / Intel `x86_64`）与 Linux `.deb`（`amd64` / `arm64`）安装包；Windows `.msi` 打包见 [WINDOWS.md](WINDOWS.md)。

## 1. Linux `.deb`（`amd64` / `arm64`）

脚本：[scripts/package-deb.sh](../scripts/package-deb.sh)

依赖：`cmake`、`ninja-build`、`g++`、`dpkg-deb`、`libssl-dev`、`libssh2-1-dev`、Qt 6 或 Qt 5 开发包（建议同时安装 `desktop-file-utils`）。

### 本机构建并打包

```bash
# x86_64 主机上生成 amd64 deb
./scripts/package-deb.sh --arch amd64 --qt-major 6

# ARM64 主机上生成 arm64 deb
./scripts/package-deb.sh --arch arm64 --qt-major 6
```

产物默认输出到 `build-deb-<arch>/packages/zerminal_<version>_<arch>.deb`。

### 复用已有构建目录（仅打包）

```bash
./scripts/package-deb.sh --arch amd64 --skip-build --build-dir build
```

### 交叉打包 ARM64

准备目标 `arm64` 的 sysroot / Qt / OpenSSL / libssh2 开发库后，通过环境变量传入工具链：

```bash
CMAKE_TOOLCHAIN_FILE=/path/to/aarch64-toolchain.cmake \
CMAKE_PREFIX_PATH=/path/to/arm64-prefix \
./scripts/package-deb.sh --arch arm64 --skip-tests
```

脚本会通过 `readelf`/`file` 校验 `usr/bin/zerminal` 的 ELF 架构，防止误把 `x86_64` 二进制打成 `arm64` 包。

### 本地安装测试

```bash
sudo apt install ./build-deb-amd64/packages/zerminal_*.deb
```

## 2. macOS `.app` 与 `.dmg`（Apple Silicon `arm64` / Intel `x86_64`）

脚本：[scripts/package-macos.sh](../scripts/package-macos.sh)

依赖：Xcode Command Line Tools、`cmake`、`ninja`、`qt`（或 `qt@5`）、`openssl@3`、`libssh2`。

### Apple Silicon（`arm64`）

```bash
ZERMINAL_BUILD_DIR=build-macos-arm64 ZERMINAL_MACOS_ARCH=arm64 ./scripts/build.sh
./scripts/package-macos.sh --arch arm64 --build-dir build-macos-arm64 --dmg
```

### Intel（`x86_64`）

```bash
ZERMINAL_BUILD_DIR=build-macos-x86_64 ZERMINAL_MACOS_ARCH=x86_64 ./scripts/build.sh
./scripts/package-macos.sh --arch x86_64 --build-dir build-macos-x86_64 --dmg
```

产物默认输出到 `<build-dir>/packages/Zerminal-<version>-macos-<arch>.dmg`（同时保留已部署并签名的 `<build-dir>/dist/zerminal.app`）。

- 使用 `--no-dmg` 可仅生成 `zerminal.app`。
- 使用 `--zip` 可额外生成 `.zip` 归档。
- 正式分发签名可通过 `ZERMINAL_CODESIGN_IDENTITY="Developer ID Application: ..."` 指定签名身份（默认 `-` 本地临时签名）。
- 脚本会使用 `lipo -archs` 校验二进制架构，确保不会将 `arm64` 产物误标为 `x86_64` 或反之。

## 3. GitHub Actions 自动打包

工作流：[.github/workflows/release.yml](../.github/workflows/release.yml)

推送 `v*` 标签或手动触发 `workflow_dispatch` 后，会并行构建并上传 4 份安装包及 SHA-256 校验文件：

- `zerminal_<version>_amd64.deb`（`ubuntu-24.04`）
- `zerminal_<version>_arm64.deb`（`ubuntu-24.04-arm`）
- `Zerminal-<version>-macos-arm64.dmg`（`macos-15`）
- `Zerminal-<version>-macos-x86_64.dmg`（`macos-15-intel`）
