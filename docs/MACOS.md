# macOS 支持

zerminal 现在同时支持 Linux 与 macOS。macOS 版本尽量使用系统原生窗口和菜单，同时保留 Tabby 风格的内容区。
本文说明构建方式、原生集成范围和当前验证状态。

## 原生集成

### 窗口与对话框

- 主窗口在 macOS 上使用系统标题栏和交通灯按钮（`Qt::Window` 默认窗口装饰），不再绘制 Linux 版的无边框窗口；
  内容区顶栏提供标签、新建终端、连接图标和设置，窗格顶部状态栏提供重连、SFTP 和分屏操作。
- 没有打开的标签时（包括关闭最后一个标签后），内容区显示与 Linux 相同的 Tabby 风格主界面；打开标签后自动切回终端。
- `ZDialog` 及其子类（设置、SSH 主机/跳板机编辑、密码提示等）使用原生标题栏和关闭按钮，隐藏原有的自绘标题栏。
- `ProfileSelectorDialog` 仍是一个无边框的搜索弹层，这是它有意的 Tabby 风格交互，而不是系统窗口。

### 系统菜单栏

主窗口创建一个无父对象的 `QMenuBar` 并启用 `nativeMenuBar`（多个窗口共享系统菜单栏）。菜单包括：

- **文件**：新建本地终端（⌘T）、配置与连接、关闭标签页（⌘W）、关闭窗格、恢复关闭的标签页（⇧⌘Z）、
  设置（⌘,）、关于、退出（⌘Q）。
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
| ⇧⌘Z | 恢复最近关闭的标签页 |
| ⇧⌘R | 重命名当前标签页 |
| ⇧⌘E / ⇧⌘O | 向右 / 向下分割窗格 |
| ⇧⌘M | 最大化 / 还原当前窗格 |
| ⇧⌘方向键 | 在窗格间切换焦点 |
| ⌃Tab / ⌃⇧Tab | 下一个 / 上一个标签页（物理 Control） |
| ⇧⌘] / ⇧⌘[ | 下一个 / 上一个标签页（备用） |
| ⌘, | 打开设置 |
| ⌘= / ⌘- / ⌘0 | 放大 / 缩小 / 重置终端字体 |
| ⇧⌘= / ⇧⌘- / ⇧⌘0 | 旧字体缩放快捷键（仍可用） |
| ⌘C / ⌘V | 复制 / 粘贴 |
| ⇧⌘C / ⇧⌘V | 旧复制/粘贴快捷键（仍可用） |
| ⇧⌘F | 在当前终端中查找 |
| ⌘Q / ⌘M | 退出 / 最小化 |

物理 Control+C 等控制字符不会因为上述应用快捷键而失效。

### 进程、Shell 与路径

- PTY 使用 macOS 的 `<util.h>` 中的 `forkpty()`；在 Linux 上使用 `<pty.h>`。CMake 只在非 Apple 平台链接 `util`。
- 子进程启动不再依赖 GNU 扩展 `execvpe()`。程序名会在父进程中按继承的 `PATH` 解析（并补充
  `/usr/local/bin`、`/usr/bin`、`/usr/sbin` 及 Homebrew 常见目录 `opt/homebrew`），然后子进程只用
  `execve()`，避免在 `fork()` 后做不必要的内存分配。
- 未配置 Shell 时，除 `$SHELL` 外还会查询当前用户的登录 Shell（`getpwuid()->pw_shell`），这与终端用户的预期一致。
- OpenSSH `ControlPath` 在 macOS 上若遇到运行目录过长导致 Unix socket 路径超限，会自动回退到 `/tmp` 下的
  用户私有目录（0700）。路径按编码后的字节长度检查，并为 OpenSSH 创建临时套接字预留空间。
  默认优先使用 Qt 运行目录，传递给 `-o` 的路径按 OpenSSH 配置语法加引号，以兼容 `Application Support`。
- 内置 SSH 在 macOS 上使用 `socket`、`accept` 和 `fcntl(FD_CLOEXEC)`，与本地 PTY 的 `forkpty` 同步，
  避免子进程在设置标志前继承套接字。Linux 保留 `SOCK_CLOEXEC` 和 `accept4`。
- 配置目录在 macOS 上默认为 `~/Library/Application Support/zerminal`（`$XDG_CONFIG_HOME` 仍然优先）。
- 界面字体优先使用系统中日韩字体，macOS 上会优先选择 `PingFang SC`。

### 应用包

- CMake 在 Apple 平台创建 `zerminal.app`，生成自定义 `Info.plist`（bundle identifier、图标、版本、
  `NSHighResolutionCapable`、`NSPrincipalClass` 和最低系统版本）。
- 应用图标由 `scripts/generate-icons.py` 生成透明背景的超椭圆圆角方块与白色 `Z_` 字形，
  同时输出 256px PNG、矢量 SVG 和 1024px `assets/zerminal.icns`。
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

脚本从开发构建 `build/zerminal.app` 复制出独立的应用包，成功后放在 `build/dist/zerminal.app`。
如设置了 `ZERMINAL_BUILD_DIR`，则使用对应构建目录下的 `dist`。可以重复打包，开发构建仍可直接运行。
打包时会把 JetBrains Mono 字体的 OFL 许可、Line Awesome 图标许可和 Tabby 图标许可复制到应用包的
`Contents/Resources/Licenses/` 目录。

- 脚本通过 Qt 的 `qmake` 查询插件和翻译目录，显式部署 Cocoa 平台插件及可用的 Qt 简体中文翻译。
  当前应用使用内嵌 PNG 与字体。若引入依赖额外 Qt 插件的新功能，需同步调整部署列表。
- `macdeployqt` 负责复制和重写依赖。即便返回码为零，日志中有 `ERROR:` 时脚本也会中止。
  本机验证中，Cocoa、Qt、libcrypto 和 libssh2 均从包内加载。其他工具链的产物需单独核对。
- 脚本检查 Mach-O 最低版本声明。若主程序或随包依赖声明的最低系统版本更高，就提高分发包的
  `LSMinimumSystemVersion`。本次构建中主程序和 libharfbuzz 要求 27.2。若要支持旧系统，需要为对应的
  `CMAKE_OSX_DEPLOYMENT_TARGET` 准备兼容的依赖并重新构建。
- 签名默认为本地临时签名，完成后执行 `codesign --verify --deep --strict`。公开分发仍需单独完成
  Developer ID 签名、公证和目标系统实测。

## 测试状态

在 macOS 27.2.1 arm64、Qt 6.12.1、OpenSSL 3.5.10、libssh2 1.11.1、OpenSSH 10.5p1 下使用以下命令验证。

```bash
./scripts/build.sh
ZERMINAL_TEST_SSHD=/usr/sbin/sshd ./scripts/test.sh
./scripts/package-macos.sh
build/dist/zerminal.app/Contents/MacOS/zerminal --version
```

- 8 个 CTest 目标全部通过，含 65 个业务测试用例。集成套件通过临时密钥和仅监听回环地址的 sshd 测试
  直连、已知主机复用、两级跳板、内置与系统 SFTP、连接共享和进度。未指定 sshd 时该套件显示为跳过。
- 临时窗口测试分别用 Cocoa 和 offscreen 平台触发菜单分屏、检查两个本地窗格、关闭并重启恢复。
  两种平台都能随主窗口关闭退出。原生菜单测试通过 Qt 动作触发，未逐项验证物理快捷键。
- 实机验证限于本机 Apple Silicon 和 Qt 6。未复测 Intel、Qt 5、其他 macOS 版本或无 Homebrew 的独立机器。
  集成套件不申请远端 PTY，实际交互式远端 Shell 仍需单独验证。
