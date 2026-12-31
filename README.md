<div align="center">

<img src="assets/zetty.png" alt="Zetty Logo" width="88" height="88" />

# Zetty

**面向 Windows、Linux 与 macOS 的现代跨平台终端**

基于 **C++17** 与 **Qt 5 / Qt 6** 构建，集成嵌套分屏、双 SSH 后端、SFTP 侧栏、隧道管理与加密密码保险库。

[![CI](https://github.com/CUMTZT/zetty/actions/workflows/ci.yml/badge.svg)](https://github.com/CUMTZT/zetty/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/tag/CUMTZT/zetty?label=release&color=2f81f7)](https://github.com/CUMTZT/zetty/tags)
![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey)
![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![Qt](https://img.shields.io/badge/Qt-5%20%2F%206-41CD52?logo=qt&logoColor=white)

**简体中文** · [繁體中文](README.zh-TW.md) · [English](README.en.md)

</div>

<p align="center">
  <img src="docs/screenshots/main.png" alt="Zetty 终端界面" width="900" />
</p>

## 核心特性

| 模块 | 说明 |
| --- | --- |
| **标签与分屏** | 多标签、嵌套分屏、拖拽重排与落点预览动画、会话恢复、运行中断线自动重连 |
| **双 SSH 后端** | 系统 OpenSSH 与内置 `libssh2`；支持多级跳板机、原生 SOCKS5 / HTTP CONNECT 代理（含认证与内置 `--proxy-bridge` 桥接，无需外部 `nc`）、主机分组、快速连接、`~/.ssh/config` 导入与连接测试 |
| **SSH 隧道** | 本地转发 `-L`、远程转发 `-R`、SOCKS 动态转发 `-D`，支持启动时自动开启与 SOCKS5 认证 |
| **SFTP 侧栏** | 目录浏览、筛选与全局搜索、上传/下载、拖拽上传、复制/移动/删除、权限修改、远程编辑、传输队列与断点续传 |
| **自研 VT 引擎** | 真彩色、宽字符、回滚历史、Alternate Screen、鼠标上报、Bracketed Paste、查找高亮与链接点击；支持在文件管理器中打开当前目录 |
| **密码保险库** | 使用 `PBKDF2-HMAC-SHA256` 与 `AES-256-GCM` 加密保存内置 SSH 与隧道凭据，支持加密导出/导入 |
| **外观与多语言** | 内置 7 套配色 + **跟随系统**自动深浅切换；界面支持简体中文、繁體中文、English 与跟随系统；字体、光标与快捷键均可自定义 |
| **原生平台集成** | Windows 使用 ConPTY（优先 PowerShell，支持中文路径与系统 OpenSSH）；macOS 原生标题栏、系统菜单栏与 Command 快捷键 |

<details>
<summary><b>查看设置与主题界面截图</b></summary>
<br />
<p align="center">
  <img src="docs/screenshots/settings.png" alt="Zetty 设置与主题界面" width="840" />
</p>
</details>

## 快速开始

构建需要：CMake 3.16+、C++17 编译器、Qt 5 或 Qt 6（Widgets）、OpenSSL、libssh2。

### Windows x64

需要 Visual Studio 2022、Windows SDK、Qt 6（MSVC 2022 x64）、OpenSSL 与 libssh2：

```powershell
.\scripts\build-windows.ps1 `
  -QtPrefix C:\Qt\6.8.3\msvc2022_64 `
  -DepsPrefix "$env:VCPKG_ROOT\installed\x64-windows"
.\build-win\dist\bin\zetty.exe
```

脚本会自动完成编译、测试和运行依赖部署。打包 MSI 可执行 `.\scripts\package-windows.ps1`（加 `-SkipBuild` 仅打包现有 `dist`）。详见 [Windows 构建与运行](docs/WINDOWS.md)。

### Linux

```bash
./scripts/bootstrap-qt5-dev.sh   # 仅在缺少 Qt 开发套件时执行
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

- 默认构建目录为 `build/`，可执行文件为 `build/zetty`。
- 默认使用 Qt 5；设置 `ZETTY_QT_MAJOR=6` 可切换 Qt 6，设置 `ZETTY_QT_PREFIX` 可指定 Qt 路径。
- 其他常用变量：`ZETTY_BUILD_DIR`、`CMAKE_BUILD_TYPE`、`JOBS`、`ZETTY_BUILD_TESTS`。
- 打包 `.deb`：`./scripts/package-deb.sh --arch amd64 --qt-major 6`。

### macOS

```bash
xcode-select --install
brew install cmake ninja qt openssl@3 libssh2
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

默认生成 `build/zetty.app`（Qt 6）。打包 `.dmg` 与更多原生集成说明见 [docs/MACOS.md](docs/MACOS.md)。

### 手动 CMake

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DZETTY_QT_MAJOR=6 \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build -j
```

未指定 `ZETTY_QT_MAJOR` 时，CMake 会优先查找 Qt 6，再回退到 Qt 5。

## 命令行与配置

```text
zetty [--config-dir <目录>] [--profile <名称或 ID>] [--no-restore] [--version] [--help]
```

| 参数 | 说明 |
| --- | --- |
| `--config-dir <目录>` | 指定配置目录 |
| `--profile <名称或 ID>` | 直接打开指定 SSH 主机，不恢复上次布局 |
| `--no-restore` | 本次启动不恢复标签与分屏布局 |
| `--version` / `--help` | 显示版本信息 / 帮助 |

配置目录按以下优先级确定：

1. `--config-dir`
2. `$ZETTY_CONFIG_DIR`
3. `$XDG_CONFIG_HOME/zetty`
4. 系统默认目录：
   - Windows：`%LOCALAPPDATA%\zetty`
   - macOS：`~/Library/Application Support/zetty`
   - Linux：`~/.config/zetty`

核心配置文件为 `config.json`（外观、终端、主机、隧道与会话布局）和 `vault.json`（加密凭据保险库）。内置 SSH 的 `known_hosts` 路径可通过 `ZETTY_KNOWN_HOSTS` 覆盖。

## 常用快捷键

> macOS 上应用快捷键使用 `Command`，终端输入仍保留物理 `Control`；完整对照见 [docs/MACOS.md](docs/MACOS.md)。所有快捷键均可在 **设置 → 快捷键** 中自定义。

| 快捷键 | 动作 |
| --- | --- |
| `Ctrl+Shift+T` | 新建本地终端标签 |
| `Ctrl+Shift+W` | 关闭当前窗格 / 标签页 |
| `Ctrl+Shift+Z` | 恢复最近关闭的标签页 |
| `Ctrl+Shift+E` / `Ctrl+Shift+O` | 向右 / 向下分割窗格 |
| `Ctrl+Shift+方向键` | 切换窗格焦点 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 切换到下一个 / 上一个标签 |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | 复制 / 粘贴选中文本 |
| `Ctrl+Shift+F` | 在当前终端中查找 |
| `Ctrl+Shift+=` / `-` / `0` | 放大 / 缩小 / 重置字体 |
| `Ctrl+,` | 打开设置 |

## 测试与文档

```bash
./scripts/test.sh
```

- [系统架构说明](docs/ARCHITECTURE.md)
- [Windows 构建与运行](docs/WINDOWS.md)
- [macOS 构建与原生集成](docs/MACOS.md)
- [多平台打包说明](docs/PACKAGING.md)
- [自动更新服务配置](docs/UPDATE_SERVER.md)

## 致谢与许可

- 内置字体 [JetBrains Mono](https://www.jetbrains.com/lp/mono/)：SIL Open Font License 1.1（[assets/fonts/OFL.txt](assets/fonts/OFL.txt)）。
- 部分图标来自 [Tabby](https://github.com/Eugeny/tabby)（MIT，[assets/icons/tabby/LICENSE](assets/icons/tabby/LICENSE)）与 [Line Awesome](https://icons8.com/line-awesome)（MIT / Good Boy License，[assets/fonts/LineAwesome-LICENSE.md](assets/fonts/LineAwesome-LICENSE.md)）。
