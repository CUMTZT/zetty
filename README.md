# zerminal

zerminal 是一个面向 **Windows、Linux 和 macOS** 的现代终端，使用 **C++17** 和 **Qt 5 / Qt 6** 构建。界面为简体中文，支持本地终端、SSH、嵌套分屏、SFTP 和加密密码保险库。

![zerminal 终端界面](docs/screenshots/main.png)

## 特性

- **标签与分屏**：多标签、嵌套分屏、拖拽重排与带落点预览的窗格移动动画、会话恢复、运行中断线自动重连。
- **双 SSH 后端**：系统 OpenSSH 与内置 libssh2；支持多级跳板机、原生 SOCKS5 / HTTP CONNECT 代理（含认证与内置 `--proxy-bridge` 桥接，无需外部 `nc`）、主机分组、快速连接、`~/.ssh/config` 导入和连接测试。
- **SSH 隧道**：本地转发 `-L`、远程转发 `-R`、SOCKS 动态转发 `-D`，支持启动时自动启动和 SOCKS5 认证。
- **SFTP 侧栏**：目录浏览、筛选和搜索、上传下载、拖拽上传、复制/移动/删除、权限修改、远程编辑、传输队列与断线续传。
- **终端体验**：自研 VT 引擎、真彩色、宽字符、回滚历史、alternate screen、鼠标上报、bracketed paste、查找高亮和链接点击；本地终端可在文件管理器中打开当前目录。
- **密码保险库**：使用 PBKDF2-HMAC-SHA256 与 AES-256-GCM 加密保存内置 SSH 和隧道凭据。
- **主题与快捷键**：7 套主题、字体与光标设置；快捷键可在“设置 → 快捷键”中自定义。
- **Windows 原生终端**使用 ConPTY，默认优先启动 PowerShell，也可指定 cmd.exe 或其他控制台程序。
  支持中文路径、终端缩放、子进程关闭确认和系统 OpenSSH。详见 [Windows 构建与运行](docs/WINDOWS.md)。
- **macOS 集成**：原生标题栏、系统菜单栏、Command 快捷键和 `.app` 打包。

## 构建与运行

需要 CMake、C++17 编译器、Qt 5 或 Qt 6（Widgets）、OpenSSL 和 libssh2。

### Windows x64

使用 VS 2022、Windows SDK、Qt 6 MSVC x64、OpenSSL 和 libssh2。在 PowerShell 中执行以下命令，路径按实际安装位置调整。

```powershell
.\scripts\build-windows.ps1 -QtPrefix C:\Qt\6.8.3\msvc2022_64 -DepsPrefix "$env:VCPKG_ROOT\installed\x64-windows"
.\build-win\dist\bin\zerminal.exe
```

脚本完成编译、测试和运行依赖部署。依赖准备、配置位置和测试范围见 [Windows 说明](docs/WINDOWS.md)。如需 MSI 安装包，可在构建后执行 `.\scripts\package-windows.ps1`（或加 `-SkipBuild` 只打包现有 `dist`）。

### Linux

```bash
./scripts/bootstrap-qt5-dev.sh   # 仅在缺少 Qt 开发套件时执行（银河麒麟）
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

- 默认构建目录为 `build/`，产物为 `build/zerminal`。
- Linux 脚本默认使用 Qt 5；可用 `ZERMINAL_QT_MAJOR=6` 切换 Qt 6，用 `ZERMINAL_QT_PREFIX` 指定 Qt 前缀。
- 其他构建变量：`ZERMINAL_BUILD_DIR`、`CMAKE_BUILD_TYPE`、`JOBS`、`ZERMINAL_BUILD_TESTS`。

### macOS

```bash
xcode-select --install
brew install cmake ninja qt openssl@3 libssh2
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

默认生成 `build/zerminal.app`，默认使用 Qt 6。更多说明见 [docs/MACOS.md](docs/MACOS.md)。

### 手动 CMake

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DZERMINAL_QT_MAJOR=6 \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.1/gcc_64
cmake --build build -j
```

未指定 Qt 主版本时，CMake 会优先查找 Qt 6，再回退到 Qt 5。

## 运行与配置

```text
zerminal [--config-dir <目录>] [--profile <名称或 ID>] [--no-restore]
```

- `--config-dir`：指定配置目录。
- `--profile`：直接打开指定 SSH 主机，不恢复上次布局。
- `--no-restore`：本次启动不恢复标签/分屏布局。
- `--version`、`--help`：显示版本和帮助。

配置目录按以下优先级确定：

1. `--config-dir`
2. `$ZERMINAL_CONFIG_DIR`
3. `$XDG_CONFIG_HOME/zerminal`
4. Windows：`%LOCALAPPDATA%\zerminal`；macOS：`~/Library/Application Support/zerminal`；Linux：`~/.config/zerminal`

主要文件为 `config.json`（设置、主机、隧道和会话布局）与 `vault.json`（加密凭据保险库）。内置 SSH 的 known_hosts 路径可用 `ZERMINAL_KNOWN_HOSTS` 覆盖。

## 常用快捷键

| 快捷键 | 动作 |
| --- | --- |
| `Ctrl+Shift+T` | 新建本地终端标签 |
| `Ctrl+Shift+W` | 关闭当前窗格/标签页 |
| `Ctrl+Shift+Z` | 恢复最近关闭的标签页 |
| `Ctrl+Shift+E` / `Ctrl+Shift+O` | 向右 / 向下分割窗格 |
| `Ctrl+Shift+方向键` | 切换窗格焦点 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 下一个 / 上一个标签 |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | 复制 / 粘贴选中文本 |
| `Ctrl+Shift+F` | 在当前终端中查找 |
| `Ctrl+Shift+=` / `-` / `0` | 放大 / 缩小 / 重置字体 |
| `Ctrl+,` | 打开设置 |

macOS 上应用快捷键使用 Command，终端输入仍使用物理 Control；完整对照见 [docs/MACOS.md](docs/MACOS.md)。所有快捷键均可在“设置 → 快捷键”中修改。

## 测试与文档

```bash
./scripts/test.sh
```

- 架构说明：[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- macOS 构建与原生集成：[docs/MACOS.md](docs/MACOS.md)

## 许可

- 内置字体 [JetBrains Mono](https://www.jetbrains.com/lp/mono/)：SIL Open Font License 1.1，见 `assets/fonts/OFL.txt`。
- 部分图标来自 [Tabby](https://github.com/Eugeny/tabby)（MIT）与 [Line Awesome](https://icons8.com/line-awesome)（MIT / Good Boy License），许可证见 `assets/icons/tabby/LICENSE` 与 `assets/fonts/LineAwesome-LICENSE.md`。
