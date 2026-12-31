<div align="center">

<img src="assets/zetty.png" alt="Zetty Logo" width="88" height="88" />

# Zetty

**A Modern Cross-Platform Terminal for Windows, Linux & macOS**

Built with **C++17** and **Qt 5 / Qt 6**, featuring nested split panes, dual SSH backends, an integrated SFTP sidebar, tunnel management, and an encrypted credential vault.

[![CI](https://github.com/CUMTZT/zetty/actions/workflows/ci.yml/badge.svg)](https://github.com/CUMTZT/zetty/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/tag/CUMTZT/zetty?label=release&color=2f81f7)](https://github.com/CUMTZT/zetty/tags)
![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey)
![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![Qt](https://img.shields.io/badge/Qt-5%20%2F%206-41CD52?logo=qt&logoColor=white)

[简体中文](README.md) · [繁體中文](README.zh-TW.md) · **English**

</div>

<p align="center">
  <img src="docs/screenshots/main-en.png" alt="Zetty Terminal" width="900" />
</p>

## Highlights

| Area | Details |
| --- | --- |
| **Tabs & Splits** | Multi-tab workspace, nested split panes, drag-and-drop pane reordering with drop preview animation, session restore, and automatic reconnect |
| **Dual SSH Backends** | System OpenSSH and built-in `libssh2`; multi-hop jump hosts, native SOCKS5 / HTTP CONNECT proxies (with auth and built-in `--proxy-bridge`, no external `nc` needed), host groups, quick connect, `~/.ssh/config` import, and connection testing |
| **SSH Tunnels** | Local (`-L`), remote (`-R`), and dynamic SOCKS (`-D`) forwarding with optional auto-start on launch and SOCKS5 authentication |
| **SFTP Sidebar** | Directory browsing, filtering and search, upload/download, drag-and-drop upload, copy/move/delete, chmod, remote file editing, transfer queue, and resume support |
| **Custom VT Engine** | True color, wide characters, scrollback history, alternate screen, mouse reporting, bracketed paste, search highlights, clickable links, and reveal-in-file-manager for local shells |
| **Credential Vault** | Encrypts built-in SSH and tunnel secrets using `PBKDF2-HMAC-SHA256` and `AES-256-GCM`, with encrypted export/import |
| **Themes & i18n** | 7 built-in themes + **Follow system** automatic light/dark switching; UI available in Simplified Chinese, Traditional Chinese, English, or Follow system; customizable fonts, cursor, and shortcuts |
| **Native Integration** | Windows uses ConPTY (PowerShell by default, Unicode paths, system OpenSSH); macOS native title bar, system menu bar, and Command shortcuts |

<details>
<summary><b>Preview Settings & Theme Picker</b></summary>
<br />
<p align="center">
  <img src="docs/screenshots/settings-en.png" alt="Zetty Settings and Themes" width="840" />
</p>
</details>

## Quick Start

Prerequisites: CMake 3.16+, a C++17 compiler, Qt 5 or Qt 6 (Widgets), OpenSSL, and libssh2.

### Windows x64

Requires Visual Studio 2022, Windows SDK, Qt 6 (MSVC 2022 x64), OpenSSL, and libssh2:

```powershell
.\scripts\build-windows.ps1 `
  -QtPrefix C:\Qt\6.8.3\msvc2022_64 `
  -DepsPrefix "$env:VCPKG_ROOT\installed\x64-windows"
.\build-win\dist\bin\zetty.exe
```

The script builds Zetty, runs the test suite, and deploys runtime dependencies. To produce an MSI installer, run `.\scripts\package-windows.ps1` (add `-SkipBuild` to package an existing `dist`). See [docs/WINDOWS.md](docs/WINDOWS.md) for details.

### Linux

```bash
./scripts/bootstrap-qt5-dev.sh   # Only needed when Qt dev packages are missing
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

- Default build directory is `build/`, producing `build/zetty`.
- Defaults to Qt 5; set `ZETTY_QT_MAJOR=6` for Qt 6, or `ZETTY_QT_PREFIX` for a custom Qt path.
- Other useful env vars: `ZETTY_BUILD_DIR`, `CMAKE_BUILD_TYPE`, `JOBS`, `ZETTY_BUILD_TESTS`.
- Build a `.deb` package: `./scripts/package-deb.sh --arch amd64 --qt-major 6`.

### macOS

```bash
xcode-select --install
brew install cmake ninja qt openssl@3 libssh2
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

Outputs `build/zetty.app` (Qt 6 by default). See [docs/MACOS.md](docs/MACOS.md) for `.dmg` packaging and native integration notes.

### Manual CMake

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DZETTY_QT_MAJOR=6 \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build -j
```

When `ZETTY_QT_MAJOR` is omitted, CMake prefers Qt 6 and falls back to Qt 5.

## CLI & Configuration

```text
zetty [--config-dir <dir>] [--profile <name-or-id>] [--no-restore] [--version] [--help]
```

| Flag | Description |
| --- | --- |
| `--config-dir <dir>` | Use a custom configuration directory |
| `--profile <name-or-id>` | Open a specific SSH profile directly without restoring the previous layout |
| `--no-restore` | Skip restoring tabs and split panes on this launch |
| `--version` / `--help` | Print version or usage information |

Configuration directory resolution order:

1. `--config-dir`
2. `$ZETTY_CONFIG_DIR`
3. `$XDG_CONFIG_HOME/zetty`
4. Platform default:
   - Windows: `%LOCALAPPDATA%\zetty`
   - macOS: `~/Library/Application Support/zetty`
   - Linux: `~/.config/zetty`

Main files are `config.json` (appearance, terminal, hosts, tunnels, and session layout) and `vault.json` (encrypted credential vault). Override the built-in SSH `known_hosts` path with `ZETTY_KNOWN_HOSTS`.

## Default Shortcuts

> On macOS, app shortcuts use `Command` while terminal input retains physical `Control`; see [docs/MACOS.md](docs/MACOS.md) for the full mapping. All shortcuts are customizable under **Settings → Shortcuts**.

| Shortcut | Action |
| --- | --- |
| `Ctrl+Shift+T` | New local terminal tab |
| `Ctrl+Shift+W` | Close current pane / tab |
| `Ctrl+Shift+Z` | Reopen last closed tab |
| `Ctrl+Shift+E` / `Ctrl+Shift+O` | Split pane right / down |
| `Ctrl+Shift+Arrow` | Move focus between panes |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / previous tab |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy / paste selection |
| `Ctrl+Shift+F` | Find in terminal |
| `Ctrl+Shift+=` / `-` / `0` | Zoom in / out / reset font size |
| `Ctrl+,` | Open Settings |

## Testing & Documentation

```bash
./scripts/test.sh
```

- [Architecture Overview](docs/ARCHITECTURE.md)
- [Windows Build & Run](docs/WINDOWS.md)
- [macOS Build & Integration](docs/MACOS.md)
- [Cross-Platform Packaging](docs/PACKAGING.md)
- [Update Server Setup](docs/UPDATE_SERVER.md)

## Credits & Licenses

- Bundled font [JetBrains Mono](https://www.jetbrains.com/lp/mono/): SIL Open Font License 1.1 ([assets/fonts/OFL.txt](assets/fonts/OFL.txt)).
- Selected icons from [Tabby](https://github.com/Eugeny/tabby) (MIT, [assets/icons/tabby/LICENSE](assets/icons/tabby/LICENSE)) and [Line Awesome](https://icons8.com/line-awesome) (MIT / Good Boy License, [assets/fonts/LineAwesome-LICENSE.md](assets/fonts/LineAwesome-LICENSE.md)).
