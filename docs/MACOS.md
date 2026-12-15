# macOS 支持

zerminal 现在同时支持 Linux 与 macOS。macOS 版本尽量使用系统原生窗口和菜单，同时保留 Tabby 风格的内容区。
本文说明构建方式、原生集成范围和当前验证状态。

## 原生集成

### 窗口与对话框

- 主窗口在 macOS 上使用系统标题栏和交通灯按钮（`Qt::Window` 默认窗口装饰），不再绘制 Linux 版的无边框窗口；
  内容区仍保留 Tabby 风格的标签栏、新建标签、配置与连接和设置按钮。
- `ZDialog` 及其子类（设置、SSH 主机/跳板机编辑、密码提示等）使用原生标题栏和关闭按钮，隐藏原有的自绘标题栏。
- `ProfileSelectorDialog` 仍是一个无边框的搜索弹层，这是它有意的 Tabby 风格交互，而不是系统窗口。

### 系统菜单栏

主窗口创建一个无父对象的 `QMenuBar` 并启用 `nativeMenuBar`（多个窗口共享系统菜单栏）。菜单包括：

- **文件**：新建本地终端（⌘T）、配置与连接、关闭标签页（⌘W）、关闭窗格、设置（⌘,）、关于、退出（⌘Q）。
- **编辑**：复制（⌘C）、粘贴（⌘V）、全选（⌘A）。这些操作优先作用于当前聚焦的 `QLineEdit`、文本编辑控件，
  否则作用于活动终端；在其他窗口（例如设置或选择器）中不会误操作主窗口终端。
- **终端**：分割、标签切换、窗格焦点切换（无快捷键提示，但原快捷键继续可用）。
- **视图**：放大/缩小/重置字体（⌘=、⌘-、⌘0）和切换全屏。
- **窗口**：最小化（⌘M）和缩放。
- **帮助**：快捷键指南。关于项位于应用菜单，由系统菜单合并规则移动。

`关于`、`设置`、`退出`使用 `QAction` 的 `AboutRole`、`PreferencesRole`、`QuitRole`，由 macOS 系统菜单栏移动到
应用菜单中。Qt 自带的隐藏/隐藏其他/显示全部等标准项也会由系统菜单管理器提供。

### 键盘语义

Qt 在 macOS 上默认把物理 Command 映射为 `Qt::ControlModifier`，把物理 Control 映射为 `Qt::MetaModifier`。
zerminal 不改变这个系统级映射，而是在终端输入层做适配：

- **应用快捷键**使用 Command（Qt 的 `ControlModifier`）：⌘T、⌘W、⌘C、⌘V、⌘A、⌘,、⌘Q、⌘M 等。
- **终端输入**使用物理 Control 作为 Ctrl（编码 `0x03`、`0x08` 等），物理 Option 作为 Meta（ESC 前缀）。
  物理 Command 不发送给终端；未被应用菜单处理的 Command 组合会被忽略。
- 终端内 Ctrl+C 仍然是中断信号，而不是复制。复制使用 ⌘C，或兼容旧习惯的 ⇧⌘C；粘贴同理。
- Qt 的 `Cmd+Tab` 被系统应用切换器占用，因此标签切换改用物理 **Control+Tab / Control+Shift+Tab**，
  并额外提供 ⇧⌘] / ⇧⌘[。
- 鼠标报告的 Ctrl/Alt 修饰位也按物理键映射；Shift 仍用于在终端启用鼠标报告时进行本地选择。

下表汇总 macOS 上常用的快捷键（Linux 版本见 README）：

| 快捷键 | 动作 |
| --- | --- |
| ⌘T / ⇧⌘T | 新建本地终端标签 |
| ⌘W | 关闭当前标签页 |
| ⇧⌘W | 关闭当前窗格（仅剩一个窗格时关闭标签页） |
| ⇧⌘E / ⇧⌘O | 向右 / 向下分割窗格 |
| ⇧⌘方向键 | 在窗格间切换焦点 |
| ⌃Tab / ⌃⇧Tab | 下一个 / 上一个标签页（物理 Control） |
| ⇧⌘] / ⇧⌘[ | 下一个 / 上一个标签页（备用） |
| ⌘, | 打开设置 |
| ⌘= / ⌘- / ⌘0 | 放大 / 缩小 / 重置终端字体 |
| ⇧⌘= / ⇧⌘- / ⇧⌘0 | 旧字体缩放快捷键（仍可用） |
| ⌘C / ⌘V | 复制 / 粘贴 |
| ⇧⌘C / ⇧⌘V | 旧复制/粘贴快捷键（仍可用） |
| ⌘Q / ⌘M | 退出 / 最小化 |

物理 Control+C 等控制字符不会因为上述应用快捷键而失效。

### 进程、Shell 与路径

- PTY 使用 macOS 的 `<util.h>` 中的 `forkpty()`；在 Linux 上使用 `<pty.h>`。CMake 只在非 Apple 平台链接 `util`。
- 子进程启动不再依赖 GNU 扩展 `execvpe()`。程序名会在父进程中按继承的 `PATH` 解析（并补充
  `/usr/local/bin`、`/usr/bin`、`/usr/sbin` 及 Homebrew 常见目录 `opt/homebrew`），然后子进程只用
  `execve()`，避免在 `fork()` 后做不必要的内存分配。
- 未配置 Shell 时，除 `$SHELL` 外还会查询当前用户的登录 Shell（`getpwuid()->pw_shell`），这与终端用户的预期一致。
- OpenSSH `ControlPath` 在 macOS 上若遇到运行目录过长导致 Unix socket 路径超限，会自动回退到 `/tmp` 下的
  用户私有目录（0700）；优先使用 Qt 的运行目录（`QStandardPaths::RuntimeLocation`）。
- 配置目录在 macOS 上默认为 `~/Library/Application Support/zerminal`（`$XDG_CONFIG_HOME` 仍然优先）。
- 界面字体优先使用系统中日韩字体，macOS 上会优先选择 `PingFang SC`。

### 应用包

- CMake 在 Apple 平台创建 `zerminal.app`，生成自定义 `Info.plist`（bundle identifier、图标、版本、
  `NSHighResolutionCapable`、`NSPrincipalClass` 和最低系统版本）。
- 应用图标由 `scripts/generate-icons.py` 从代码生成的 1024px 源图打包为 `assets/zerminal.icns`。
- `scripts/package-macos.sh` 调用 Homebrew Qt 提供的 `macdeployqt` 部署 Qt 框架和插件，并在 macOS 上
  使用 `codesign --force --deep --sign -` 做本地临时签名。签名身份可通过 `ZERMINAL_CODESIGN_IDENTITY` 覆盖。

## 构建要求

- macOS：Apple Silicon 或 Intel 均可。Qt 6.12 LTS 的[官方平台要求](https://doc.qt.io/qt-6.12/macos.html)
  为 macOS 14.4 或更高、Xcode 16+；Qt 5 构建可面向更旧的 macOS，但本仓库当前只对 Linux 的 Qt 5 做过完整自动化验证。
- Xcode 命令行工具：`xcode-select --install`。
- Homebrew 依赖：

```bash
brew install cmake ninja qt openssl@3 libssh2
```

- macOS 上的默认 Qt 主版本是 Qt 6；如果本机同时有 Qt 5，使用 `ZERMINAL_QT_MAJOR=5` 可选择它。
- 也可使用 Qt 官方安装器或其他位置的 Qt，通过 `ZERMINAL_QT_PREFIX` 指定前缀。

## 构建

```bash
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

默认构建目录为 `build/`，产物为 `build/zerminal.app`。Qt 版本/前缀可通过环境变量覆盖：

```bash
# Homebrew Qt 6（默认）
./scripts/build.sh

# 如果有 Homebrew Qt 5
brew install qt@5
ZERMINAL_QT_MAJOR=5 ./scripts/build.sh

# 使用指定 Qt 前缀，例如 Qt 官方安装器的 Qt 6.12.1
ZERMINAL_QT_MAJOR=6 ZERMINAL_QT_PREFIX="$HOME/Qt/6.12.1/macos" ./scripts/build.sh
```

`ZERMINAL_QT_MAJOR` 留空时 macOS 脚本默认选择 6，Linux 脚本默认选择 5；CMake 本身在未指定主版本时先找 Qt 6，
再回退到 Qt 5。CMake 不锁定 Qt 5 的小版本，`find_package(Qt5 REQUIRED ...)` 会接受 CMake 能找到的任意 Qt 5 开发套件。

### Apple Silicon 与 Intel

代码、CMake 和脚本对 `arm64` 与 `x86_64` 使用同一套实现。默认为本机架构构建：

- Apple Silicon：`arm64`
- Intel：`x86_64`

两种架构可以分别在对应机器上构建。若需要单个通用二进制，必须保证 Qt、OpenSSL、libssh2 也同时包含两种架构，
然后设置：

```bash
ZERMINAL_MACOS_ARCH="arm64;x86_64" ./scripts/build.sh
```

Homebrew 的普通预编译包通常只包含本机架构，因此通用构建往往需要自行准备通用版依赖，或在两台机器上分别构建。
`scripts/package-macos.sh` 每次针对一个 `.app` 工作。

最低系统版本会写入 `Info.plist`：

- Qt 6.12 及以上默认 `14.4`；
- Qt 6 较旧版本默认 `11.0`；
- Qt 5 默认 `10.13`。

可用 `-DZERMINAL_MACOS_MIN_VERSION`（或 CMake 的 `CMAKE_OSX_DEPLOYMENT_TARGET`）覆盖。Qt 6.12 本身要求
macOS 14.4+，因此不要仅通过修改 Info.plist 来假定旧系统可以运行 Qt 6.12 应用。

## 打包

```bash
./scripts/package-macos.sh
```

脚本会在 `build/zerminal.app` 上：

1. 使用 `macdeployqt -always-overwrite` 复制 Qt 框架、平台插件和图片格式插件；
2. 用 `codesign` 做本地临时签名（默认 `-`）。

注意：

- `macdeployqt` 只负责 Qt。OpenSSL 与 libssh2 来自 Homebrew，默认**不会**被复制进 `.app`；目标机器仍需通过
  Homebrew 或手动部署提供这两个库。若用于分发，应把这两个动态库一并放入 `Contents/Frameworks` 并修复
  `install_name`，或改用静态链接。
- 本地临时签名只适合在本机或受控环境运行。对外分发需要 Developer ID 签名与 Apple notarization。
- 若要分发给 Intel 和 Apple Silicon 用户，应分别提供对应架构的 `.app`，或构建上述通用二进制。

## 测试状态

- Linux：Qt 5.12.12、Qt 5.15.13、Qt 6.12.1 均已通过完整构建和 7 项测试。
- macOS 条件编译分支：已使用 Qt 5.15.13 和 Qt 6.12.1 头文件做过编译检查；`Info.plist` 与 `.icns`
  已做格式校验。当前开发环境是 Linux，尚未在真实 macOS 上执行窗口、菜单栏、原生对话框和 `.app` 的运行时验证。
- 首次在 Mac 上运行时，建议先执行 `./scripts/build.sh && ./scripts/test.sh`，再检查菜单栏、⌘C/⌘V、
  物理 Control+C、窗口缩小/全屏和 `.app` 图标。若遇到 macOS 构建或运行报错，请把完整日志和目标架构一并发回。

`test_builtinssh_integration` 在 macOS 上默认会自动跳过（它需要的用户态 sshd 沙盒来自 Linux 的
`.deps/openssh-server`）。可以在本机安装 OpenSSH 服务端后令 `ZERMINAL_TEST_SSHD=/usr/sbin/sshd` 再运行测试。
