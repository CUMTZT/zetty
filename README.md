# zerminal

zerminal 是一个面向 **Qt 5.12 + C++17** 的现代 Linux 终端。它采用无边框自绘窗口、JetBrains Mono 字体、
多标签与嵌套分屏、双 SSH 后端（系统 OpenSSH / 内置 libssh2）、多级跳板机、SFTP 文件传输，以及由主密码加密的本地密码保险库。
界面为简体中文，整体视觉参考 Tabby 的紧凑扁平深色风格，主界面不保留常驻侧栏；配置与会话布局会自动保存。

![zerminal 主界面（Tabby Dark，无侧栏）](docs/screenshots/main.png)

## 功能

- **现代界面**：无边框窗口、自绘标题栏/标签栏/终端渲染，7 套主题（Tabby Dark、午夜蓝、Tokyo Night、One Dark、Dracula、
  Nord、日光），新配置默认使用 Tabby Dark；JetBrains Mono 字体，支持字体、字号、行高、光标样式与光标闪烁设置。
  顶栏和窗口控制图标直接使用 Tabby 源码中的 SVG（新增标签、配置与连接、设置齿轮、关闭、勾选、上传/下载等），
  其余通用图标使用 Line Awesome 线条图标集。
- **Tabby 风格选择器**：顶栏标签从左侧开始，`+` 新建本地终端，旁边的“配置与连接”按钮打开 Tabby 风格的搜索选择器：
  搜索框、分组标题、主机图标和地址、上下键/Enter 选择，以及“新建 SSH 主机 / 管理 SSH 主机”入口。
- **标签与分屏**：多标签页；顶栏标签参考 Tabby 风格，使用扁平选中态和序号，悬停标签显示关闭按钮；
  窗格可向右或向下分割，支持多层嵌套；`Ctrl+Shift+方向键` 在窗格间按方向切换。分屏时每个窗格标题栏左侧
  有六点拖动手柄，可拖到另一个窗格的上/下/左/右边缘来重新排列拆分；拖动时显示目标窗格和落点，且不会破坏
  终端会话内容。
  单窗格时不显示边框；分屏后以细边框区分各窗格，当前焦点窗格使用亮灰色边框。窗格顶部显示连接信息
  （SSH 为 `user@host:port`，本地终端为本机 `user@host`），每个窗格都有“重新连接”按钮（运行中也可点击重启当前会话），
  右侧保留 SFTP（SSH 窗格）、分屏和关闭按钮，不再显示标题文字。
- **会话恢复**：保存打开的标签、分屏树、分隔比例、活动标签和窗口几何信息。默认恢复上次布局，
  并且默认自动重连 SSH 主机；两项行为都可以在设置中关闭。
- **双 SSH 后端**：
  - **OpenSSH**：调用系统 `ssh`，支持 `ProxyJump`、多级跳板、`~/.ssh/config`（包含 Include）、额外 ssh 参数和终端内交互认证。
  - **内置 SSH**：使用 libssh2 在本进程内建立连接、转发通道和认证，凭据可以通过主密码加密的保险库保存；
    支持密码、公钥文件和 SSH Agent 认证。
- **多级跳板机**：跳板机可复用、排序；OpenSSH 后端生成临时 ssh config 串联跳板链，内置后端通过 direct-tcpip 通道逐级转发。
- **SSH 主机分组**：每个 SSH 主机可设置可选分组；“配置与连接”选择器按分组展示，未分组主机集中放在最后；
  设置页的主机条目会显示分组标签。
- **SFTP 文件传输**：SSH 窗格顶部有 Tabby 风格的 SFTP 入口；打开后 SFTP 以可调整宽度的右侧栏与终端并排显示，
  点击终端不会关闭侧栏，打开侧栏也不会抢走终端键盘焦点。可通过面包屑浏览远程目录、筛选列表、上传/下载文件、
  新建目录和删除文件/空目录；侧栏底部显示传输进度、百分比和已传/总大小。窄侧栏会自动隐藏修改时间/权限列，
  优先保证文件名可见。打开侧栏时优先定位到终端当前工作目录（通过 OSC 7 或 OSC 1337;CurrentDir 的 shell
  integration 上报）；没有上报或目录不可访问时回退到 SFTP 主目录。
  OpenSSH 主机使用系统 `sftp`，并复用已连接终端的 OpenSSH 连接（包括跳板链和交互式认证）；
  内置 SSH 主机使用 libssh2 SFTP。
- **密码保险库**：PBKDF2-HMAC-SHA256（210000 次迭代）+ AES-256-GCM，文件权限 0600；主密码不会写入磁盘。
  支持创建、解锁、锁定、修改主密码和删除条目。
- **自研 VT 终端引擎**：UTF-8、宽字符与组合字符、回滚缓冲、alternate screen、滚动区域、
  SGR 256/真彩色、标题与 cwd OSC（OSC 7 / OSC 1337）、鼠标报告、bracketed paste、DECSCUSR 光标等。
- **剪贴板与鼠标**：选中即复制可选、括号粘贴、中键粘贴、右键菜单、滚轮回滚。
- **配置安全**：JSON 原子写入、字段规范化与数量/深度限制；损坏的配置文件会在启动时备份后回退默认值。

## 截图

外观设置：主题卡片和终端字体/光标设置。

![外观设置](docs/screenshots/settings-appearance.png)

顶栏“配置与连接”选择器：Tabby 风格的搜索弹层，按分组列出 SSH 主机，支持键盘选择及新建/管理入口。

![配置与连接选择器](docs/screenshots/profile-selector.png)

SSH 主机编辑器：同时展示分组、内置 SSH、跳板机和公钥认证。

![SSH 主机编辑器](docs/screenshots/profile-editor.png)

SSH 窗格右侧的 SFTP 侧栏：面包屑路径、目录列表、筛选/新建目录/上传/下载/删除操作和传输进度。

![SFTP 右侧栏](docs/screenshots/sftp-panel.png)

拖动分屏手柄时，其他窗格会显示四向落点；松开即可按上/下/左/右方向重排当前标签页内的拆分。

![拖动分屏手柄](docs/screenshots/pane-drag.png)

选择私钥文件时使用非原生 Qt 文件对话框，隐藏文件和隐藏目录（包括 `.ssh`）始终显示；
标准 Qt 文件对话框会加载系统的 `qt_zh_CN` 翻译。

![私钥文件浏览](docs/screenshots/file-dialog.png)

## 构建与运行

目标环境为银河麒麟 V10 SP1（Qt 运行时 5.12.12，无 sudo 权限）。Qt 运行时库和 `libssh2`/OpenSSL
运行时已由系统提供，但缺少 `qtbase5-dev`，因此项目通过脚本把开发用 `.deb` 包解压到项目内的 `.deps/`，
不修改系统目录。

### 一键流程

```bash
./scripts/bootstrap-qt5-dev.sh   # 仅在需要时执行；准备 .deps/ 开发套件
./scripts/build.sh               # 配置并编译 Release 版本
./scripts/test.sh                # 运行核心与 SSH 集成测试
./scripts/run.sh                 # 启动程序
```

说明：

- `bootstrap-qt5-dev.sh` 会优先使用 `.deps/debs/` 中已有的 `.deb` 文件；缺少时会用 `apt-get download`
  下载。如果环境无法联网，可以手动把以下包放入 `.deps/debs/` 后重新运行脚本：
  `qtbase5-dev`、`qtbase5-dev-tools`、`qt5-qmake`、`qtchooser`、`libssl-dev`、`libssh2-1-dev`、
  `openssh-server`（仅集成测试使用）。
- 默认构建目录是 `build/`，产物为 `build/zerminal`。可以使用环境变量覆盖：
  `ZERMINAL_BUILD_DIR`、`CMAKE_BUILD_TYPE`、`JOBS`、`ZERMINAL_BUILD_TESTS`。
- 系统需要具备 Qt 5 运行时、OpenSSL 1.1 运行时、libssh2 运行时，以及 CMake、C++17 编译器、
  `dpkg-deb` 等基础工具。在 Kylin V10 SP1 上这些均已提供。
- `scripts/run.sh` 会设置本地 Qt 库路径后启动 `build/zerminal`；也可以直接运行已构建的二进制。

### 手动 CMake

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$PWD/.deps/qt5/usr;$PWD/.deps/extra/usr"
cmake --build build -j4
```

程序使用 CMake 的 `AUTOMOC`、`AUTORCC` 和 `AUTOUIC`。界面采用混合方式：

- `ProfileEditorForm.ui`、`JumpHostEditorForm.ui`：SSH 主机/跳板机编辑器的静态表单；
- `SettingsAppearancePage.ui`、`SettingsTerminalPage.ui`：设置中外观、终端页的静态表单；
- 终端、标题栏、标签栏、分屏卡片、主题预览等自绘控件和动态列表页保留 C++ 构建。

## 命令行选项

```text
zerminal [--config-dir <目录>] [--profile <名称或 ID>] [--no-restore]
```

- `--config-dir`：指定配置目录，优先于环境变量和默认路径。
- `--profile`：启动时直接打开指定 SSH 主机（按名称忽略大小写匹配，或按 ID 匹配），不会恢复上次布局。
- `--no-restore`：本次启动不恢复标签/分屏布局。
- `--version`、`--help`：显示版本和帮助。

## 配置与数据

配置目录按以下优先级确定：

1. `--config-dir` 命令行参数
2. `$ZERMINAL_CONFIG_DIR`
3. `$XDG_CONFIG_HOME/zerminal`
4. `~/.config/zerminal`

其中包含：

- `config.json`：外观、终端、SSH、会话恢复、窗口、SSH 主机、跳板机和已保存的分屏布局。
- `vault.json`：主密码加密后的凭据保险库（文件权限 0600）。

配置采用原子写入。加载时会规范化主题、字号、行高、SSH 后端/认证方式、主机分组、主机与跳板机引用，
并限制标签/窗格数量和布局深度。若 `config.json` 无法解析，程序会先把它重命名为
`config.json.corrupt-<时间戳>`，然后以默认配置启动。

`ZERMINAL_KNOWN_HOSTS` 可以覆盖内置 SSH 后端使用的 known_hosts 路径；未设置时使用 `~/.ssh/known_hosts`。

## SSH 后端与跳板机

每个 SSH 主机可以选择一种连接方式：

- **OpenSSH**（默认）：依赖系统 `ssh`。跳板链通过生成的临时 ssh config 和 `ProxyJump` 表达；
  认证完全由系统 ssh 在终端内处理，因此天然支持键盘交互、OTP、ProxyCommand 等 OpenSSH 功能。
  额外的 ssh 参数会原样附加到命令中，编辑器会先解析引号以防参数拼接错误。
- **内置 SSH**：依赖 libssh2。支持自动/密码/公钥/Agent 认证；密码和私钥口令可以在连接时勾选保存到保险库。
  跳板链中的每一级都可以有独立的私钥和认证方式。宿主密钥未知时会提示确认指纹并写入 known_hosts。

跳板机按编辑器列表顺序连接，可被多个 SSH 主机复用。删除被引用的跳板机时会提示并同时从这些主机中移除。

SSH 主机还支持可选的**分组**。在主机编辑器的“分组”字段中选择已有分组，或直接输入新分组名称；
选择“未分组”可把主机移出当前分组。分组保存在 `config.json` 中；顶栏“配置与连接”选择器按分组名称排序展示，
并在组内保留主机顺序；没有分组的主机会显示在“未分组”下（所有主机都未分组时不会额外显示分组标题）。
选择器底部的“新建 SSH 主机…”和“管理 SSH 主机…”分别提供快速新建和完整管理入口；跳板机与密码保险库在设置中管理。

### 内置 SSH 的已知限制

内置后端使用的系统 libssh2 版本为 1.8.0。该版本在当前 Kylin 构建中不支持 Ed25519 主机密钥；
服务器需要使用 RSA/ECDSA 主机密钥。现代 OpenSSH `openssh-key-v1` 私钥格式也可能无法被 libssh2 直接读取，
此时建议使用 ssh-agent 或切换到 OpenSSH 后端。内置后端也不实现 keyboard-interactive / OTP 认证；
需要这些能力时请使用 OpenSSH 后端。

SFTP 会按主机后端选择传输实现：OpenSSH 主机使用系统 `sftp`，并在 OpenSSH 终端启动时启用连接共享
（ControlMaster）；终端连接建立后打开 SFTP 会复用该连接，因此密码、私钥口令、跳板链和交互式认证都不需要再次输入。
内置 SSH 主机继续使用 libssh2 SFTP，认证与终端共用同一套提示/保险库流程。若 OpenSSH 主机没有已连接的终端且需要交互式密码，
SFTP 会因为批处理模式无法提示密码而失败；先连接该主机的终端即可。SFTP 当前支持文件级上传/下载、目录浏览、筛选、
新建目录以及删除文件/空目录。传输时 SFTP 侧栏底部状态栏显示当前文件、百分比、已传/总大小和进度条；OpenSSH 后端的进度
通过查询远端文件大小更新（上传）或本地文件增长更新（下载），内置后端由 libssh2 直接报告字节进度。

SFTP 的初始目录来自终端上报的当前目录：Tabby/iTerm2 的 shell integration 会发送 OSC 1337;CurrentDir，
zsh/bash 也可以发送 OSC 7。以 zsh 为例，在远端 `~/.zshrc` 中加入：

```zsh
autoload -Uz add-zsh-hook
_zerminal_osc7() { printf '\033]7;file://%s%s\033\\' "$HOST" "$PWD" }
add-zsh-hook precmd _zerminal_osc7
```

自动化测试在无 PTY 权限的构建环境中以无 PTY 会话验证了内置 SSH 的公钥认证、known_hosts 复用、数据转发和两级跳板。
真实服务器分配远程 PTY 需要服务器端的 `/dev/pts` 权限，需在目标环境进一步验证。

## 密码保险库

密码保险库只用于内置 SSH 的凭据：

- 创建主密码后，在连接内置 SSH 主机或跳板机时，凭据提示中会出现“保存到密码保险库”选项；
- 解锁后，后续连接自动使用已保存的密码/口令；
- 应用启动时保险库保持锁定，只有需要凭据时才会提示解锁；
- 主密码忘记后无法恢复保险库内容；
- 保险库操作（创建、解锁、修改主密码、删除条目）立即生效，设置对话框的“取消”不会回滚这些操作。

## 快捷键

| 快捷键 | 动作 |
| --- | --- |
| `Ctrl+Shift+T` | 新建本地终端标签 |
| `Ctrl+Shift+W` | 关闭当前窗格；只剩一个窗格时关闭标签页 |
| `Ctrl+Shift+E` | 向右分割窗格 |
| `Ctrl+Shift+O` | 向下分割窗格 |
| `Ctrl+Shift+方向键` | 在窗格间切换焦点 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 下一个 / 上一个标签 |
| `Ctrl+PgDown` / `Ctrl+PgUp` | 下一个 / 上一个标签 |
| `Ctrl+,` | 打开设置 |
| `Ctrl+Shift+=` / `Ctrl+Shift+-` / `Ctrl+Shift+0` | 放大 / 缩小 / 重置终端字体 |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | 复制 / 粘贴选中文本 |
| `Shift+Insert` | 粘贴 |

终端内的鼠标选择、双击选词、中键粘贴、右键菜单（复制、粘贴、全选、清空回滚、分屏、重新连接、关闭窗格）
以及窗格顶部的重新连接按钮
均遵循 xterm 习惯；应用启用鼠标报告时会按住 `Shift` 进行本地选择。

## 测试

```bash
./scripts/test.sh
```

测试目标包括：

- 配置加载/保存与布局规范化；
- OpenSSH 命令与跳板链生成；
- VT 终端引擎；
- PTY 进程；
- 凭据保险库加密；
- 会话启动器（内置 SSH 计划、缺少用户名校验）；
- 内置 SSH 集成测试（使用本地用户态 `sshd` 验证认证、known_hosts 复用、两级跳板、libssh2 与系统 sftp 文件传输、
  OpenSSH 连接共享和系统 SFTP 传输进度）。

集成测试会在 `.deps/openssh-server/usr/sbin/sshd` 可用时自动运行。

## 项目结构

```text
src/core/      配置、会话启动、SSH 命令构建、PTY、终端引擎、保险库、内置 libssh2 后端
src/ui/        自绘界面组件、ZDialog、编辑器、设置、主窗口
src/ui/*.ui    Qt Designer 静态表单（混合方案）
tests/         Qt Test 核心测试与 SSH 集成测试
scripts/       依赖引导、构建、运行、测试脚本
assets/        字体、图标、桌面入口
resources/     Qt 资源清单
docs/          架构说明与截图
```

更详细的设计说明见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)。

## 字体许可

项目内置 JetBrains Mono 字体，依据 SIL Open Font License 1.1 分发；许可证文件见
`assets/fonts/OFL.txt`。

## 图标许可

顶栏和窗口控制图标来自 [Tabby](https://github.com/Eugeny/tabby) 源码（MIT License，许可证见
`assets/icons/tabby/LICENSE`），包括新增标签、配置与连接、设置齿轮、关闭/勾选、上传/下载图标以及窗口控制形状。
其余通用线条图标采用 [Line Awesome](https://icons8.com/line-awesome)（基于 Font Awesome 5 的线条版本，
MIT / Good Boy License）；许可证见 `assets/fonts/LineAwesome-LICENSE.md`。
