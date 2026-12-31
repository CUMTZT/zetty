<div align="center">

<img src="assets/zetty.png" alt="Zetty Logo" width="88" height="88" />

# Zetty

**面向 Windows、Linux 與 macOS 的現代跨平台終端機**

基於 **C++17** 與 **Qt 5 / Qt 6** 建置，整合巢狀分割畫面、雙 SSH 後端、SFTP 側邊欄、隧道管理與加密密碼保險庫。

[![CI](https://github.com/CUMTZT/zetty/actions/workflows/ci.yml/badge.svg)](https://github.com/CUMTZT/zetty/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/tag/CUMTZT/zetty?label=release&color=2f81f7)](https://github.com/CUMTZT/zetty/tags)
![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey)
![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)
![Qt](https://img.shields.io/badge/Qt-5%20%2F%206-41CD52?logo=qt&logoColor=white)

[简体中文](README.md) · **繁體中文** · [English](README.en.md)

</div>

<p align="center">
  <img src="docs/screenshots/main-zh-TW.png" alt="Zetty 終端機介面" width="900" />
</p>

## 核心特色

| 模組 | 說明 |
| --- | --- |
| **分頁與分割** | 多分頁、巢狀分割畫面、拖曳重排與落點預覽動畫、工作階段還原、執行中斷線自動重連 |
| **雙 SSH 後端** | 系統 OpenSSH 與內建 `libssh2`；支援多級跳板機、原生 SOCKS5 / HTTP CONNECT 代理（含驗證與內建 `--proxy-bridge` 橋接，無需外部 `nc`）、主機群組、快速連線、`~/.ssh/config` 匯入與連線測試 |
| **SSH 隧道** | 本機轉發 `-L`、遠端轉發 `-R`、SOCKS 動態轉發 `-D`，支援啟動時自動開啟與 SOCKS5 驗證 |
| **SFTP 側邊欄** | 目錄瀏覽、篩選與搜尋、上傳/下載、拖曳上傳、複製/移動/刪除、權限修改、遠端編輯、傳輸佇列與斷點續傳 |
| **自研 VT 引擎** | 真彩色、寬字元、回捲歷史、Alternate Screen、滑鼠回報、Bracketed Paste、尋找醒目提示與連結點擊；支援在檔案管理員開啟目前目錄 |
| **密碼保險庫** | 使用 `PBKDF2-HMAC-SHA256` 與 `AES-256-GCM` 加密保存內建 SSH 與隧道憑證，支援加密匯出/匯入 |
| **外觀與多語言** | 內建 7 套配色 + **跟隨系統**自動深淺切換；介面支援简体中文、繁體中文、English 與跟隨系統；字型、游標與快捷鍵皆可自訂 |
| **原生平台整合** | Windows 使用 ConPTY（優先 PowerShell，支援中文路徑與系統 OpenSSH）；macOS 原生標題列、系統選單列與 Command 快捷鍵 |

<details>
<summary><b>檢視設定與主題介面截圖</b></summary>
<br />
<p align="center">
  <img src="docs/screenshots/settings-zh-TW.png" alt="Zetty 設定與主題介面" width="840" />
</p>
</details>

## 快速開始

建置需求：CMake 3.16+、C++17 編譯器、Qt 5 或 Qt 6（Widgets）、OpenSSL、libssh2。

### Windows x64

需要 Visual Studio 2022、Windows SDK、Qt 6（MSVC 2022 x64）、OpenSSL 與 libssh2：

```powershell
.\scripts\build-windows.ps1 `
  -QtPrefix C:\Qt\6.8.3\msvc2022_64 `
  -DepsPrefix "$env:VCPKG_ROOT\installed\x64-windows"
.\build-win\dist\bin\zetty.exe
```

腳本會自動完成編譯、測試與執行相依套件部署。打包 MSI 可執行 `.\scripts\package-windows.ps1`（加 `-SkipBuild` 僅打包現有 `dist`）。詳見 [Windows 建置與執行](docs/WINDOWS.md)。

### Linux

```bash
./scripts/bootstrap-qt5-dev.sh   # 僅在缺少 Qt 開發套件時執行
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

- 預設建置目錄為 `build/`，執行檔為 `build/zetty`。
- 預設使用 Qt 5；設定 `ZETTY_QT_MAJOR=6` 可切換 Qt 6，設定 `ZETTY_QT_PREFIX` 可指定 Qt 路徑。
- 其他常用變數：`ZETTY_BUILD_DIR`、`CMAKE_BUILD_TYPE`、`JOBS`、`ZETTY_BUILD_TESTS`。
- 打包 `.deb`：`./scripts/package-deb.sh --arch amd64 --qt-major 6`。

### macOS

```bash
xcode-select --install
brew install cmake ninja qt openssl@3 libssh2
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

預設產生 `build/zetty.app`（Qt 6）。打包 `.dmg` 與更多原生整合說明見 [docs/MACOS.md](docs/MACOS.md)。

### 手動 CMake

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DZETTY_QT_MAJOR=6 \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64
cmake --build build -j
```

未指定 `ZETTY_QT_MAJOR` 時，CMake 會優先尋找 Qt 6，再回退至 Qt 5。

## 命令列與設定

```text
zetty [--config-dir <目錄>] [--profile <名稱或 ID>] [--no-restore] [--version] [--help]
```

| 參數 | 說明 |
| --- | --- |
| `--config-dir <目錄>` | 指定設定目錄 |
| `--profile <名稱或 ID>` | 直接開啟指定 SSH 主機，不還原上次配置 |
| `--no-restore` | 本次啟動不還原分頁與分割畫面配置 |
| `--version` / `--help` | 顯示版本資訊 / 說明 |

設定目錄依以下優先順序決定：

1. `--config-dir`
2. `$ZETTY_CONFIG_DIR`
3. `$XDG_CONFIG_HOME/zetty`
4. 系統預設目錄：
   - Windows：`%LOCALAPPDATA%\zetty`
   - macOS：`~/Library/Application Support/zetty`
   - Linux：`~/.config/zetty`

核心設定檔為 `config.json`（外觀、終端機、主機、隧道與工作階段配置）和 `vault.json`（加密憑證保險庫）。內建 SSH 的 `known_hosts` 路徑可透過 `ZETTY_KNOWN_HOSTS` 覆寫。

## 常用快捷鍵

> macOS 上應用程式快捷鍵使用 `Command`，終端機輸入仍保留實體 `Control`；完整對照見 [docs/MACOS.md](docs/MACOS.md)。所有快捷鍵皆可在 **設定 → 快捷鍵** 中自訂。

| 快捷鍵 | 動作 |
| --- | --- |
| `Ctrl+Shift+T` | 新增本機終端機分頁 |
| `Ctrl+Shift+W` | 關閉目前窗格 / 分頁 |
| `Ctrl+Shift+Z` | 還原最近關閉的分頁 |
| `Ctrl+Shift+E` / `Ctrl+Shift+O` | 向右 / 向下分割窗格 |
| `Ctrl+Shift+方向鍵` | 切換窗格焦點 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 切換至下一個 / 上一個分頁 |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | 複製 / 貼上選取文字 |
| `Ctrl+Shift+F` | 在目前終端機中尋找 |
| `Ctrl+Shift+=` / `-` / `0` | 放大 / 縮小 / 重設字型 |
| `Ctrl+,` | 開啟設定 |

## 測試與文件

```bash
./scripts/test.sh
```

- [系統架構說明](docs/ARCHITECTURE.md)
- [Windows 建置與執行](docs/WINDOWS.md)
- [macOS 建置與原生整合](docs/MACOS.md)
- [多平台打包說明](docs/PACKAGING.md)
- [自動更新服務設定](docs/UPDATE_SERVER.md)

## 致謝與授權

- 內建字型 [JetBrains Mono](https://www.jetbrains.com/lp/mono/)：SIL Open Font License 1.1（[assets/fonts/OFL.txt](assets/fonts/OFL.txt)）。
- 部分圖示來自 [Tabby](https://github.com/Eugeny/tabby)（MIT，[assets/icons/tabby/LICENSE](assets/icons/tabby/LICENSE)）與 [Line Awesome](https://icons8.com/line-awesome)（MIT / Good Boy License，[assets/fonts/LineAwesome-LICENSE.md](assets/fonts/LineAwesome-LICENSE.md)）。
