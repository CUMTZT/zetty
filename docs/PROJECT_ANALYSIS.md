# zerminal 工程分析报告

2026-12-15 · `master` / `14c26d6` · 应用版本 `0.1.0`

> **修复进展**　以下报告保留 `14c26d6` 的基线结论与行号。后续已在工作区修复 macOS 编译、OpenSSH 路径、SFTP 列表和离屏退出问题，调整打包脚本，并通过 8 个测试目标。最新验证范围见 [macOS 说明](MACOS.md)。

## 结论

zerminal 是用 C++17 和 Qt Widgets 开发的桌面终端。一个窗格可以运行本地 Shell、系统 OpenSSH 或内置 libssh2 会话。三条路径共用自研 VT 引擎、输入编码和绘制逻辑。工程已经具备嵌套分屏、会话布局恢复、跳板链、两种 SFTP 客户端和本地凭据保险库。

**当前提交在本次 macOS arm64 环境上无法直接构建。** 阻塞点位于内置 SSH 的套接字创建与接收。该文件始终编入核心库，因此只用本地终端或系统 OpenSSH 也会遇到这个问题。解决编译问题后，系统 SFTP 还有两处经实测确认的兼容性问题。临时副本经过三组小范围调整后，全部 7 个 CTest 目标通过，包含实际运行的本地 SSH 集成测试。仓库源码未应用这些调整。

**建议先恢复 macOS 的可构建性和系统 SFTP 的可用性，再处理文件覆盖和连接目标一致性。** 后两项涉及用户数据，优先级高于大文件拆分。当前测试对核心逻辑有较好的回归基础，窗口、跨模块状态和异常中断仍需补测。

## 1. 本机验证与证据

本次按提交导出临时副本，逐步改变一个因素并复测。环境为 macOS 27.2.1 arm64、Apple Clang 21、CMake 4.5.1、Ninja、Qt 6.12.1、OpenSSL 3.5.10、libssh2 1.11.1、OpenSSH 10.5p1。使用 Release 构建。

| 阶段 | 本轮条件 | 观察结果 |
| --- | --- | --- |
| 原始提交 | 在仓库执行 `./scripts/build.sh` | CMake 配置成功。核心库编译出现 4 条错误，涉及 3 个调用点，未生成可执行程序 |
| 临时副本 A | 为 3 个调用点改用普通 `socket` 或 `accept`，随后用 `fcntl` 设置 `FD_CLOEXEC`，失败则关闭描述符 | 完成编译。默认测试显示 7/7，但 Qt Test 日志显示 SSH 集成套件在初始化时跳过，实际执行了其余 6 个套件 |
| A 启用集成 | 指定系统 `/usr/sbin/sshd`，测试自行创建临时密钥和 3 个回环监听实例 | 7 个业务用例中 4 个通过。直连、known_hosts 复用、两级跳板、内置 SFTP 均通过。系统 SFTP 操作、连接共享、进度 3 个用例均在解析 ControlPath 时失败 |
| 临时副本 B | 在 A 上只给 ControlPath 值加 OpenSSH 配置语法引号 | 连接共享、进度通过。系统 SFTP 操作在列目录后查找已上传文件失败，剩 1 个用例失败 |
| 临时副本 C | 在 B 上将列表结果中的路径取末段作为文件名 | 重建后 7/7 个目标通过，扣除各套件初始化与清理共 63 个用例通过，0 跳过。SSH 集成的 7 个业务用例全部通过，Qt Test 加上初始化和清理共记 9 项 |
| C 离屏测试 | 临时加入定时测试代码，独立配置目录，使用 `/bin/sh`。触发分屏后关闭，再分别正常启动和加 `--no-restore` 启动 | 1 个标签内从 1 个窗格变为 2 个，重启后 2 个均运行。加参数时仅 1 个运行，关闭后持久化布局也变成单窗格 |

**验证边界**　离屏测试中关闭主窗口后仍有可见的独立 `QMenuBar`，首次等待退出超时，后续通过定时调用 `QApplication::quit()` 退出。这不能推断原生 Cocoa 下的关闭行为。集成测试在 [test_builtinssh_integration.cpp](../tests/test_builtinssh_integration.cpp#L103) 显式关闭远端 PTY 分配。未复测 Linux、Qt 5、外部服务器、原生菜单和快捷键，也未做长时间性能测试。

### 三个问题为何会依次暴露

1. [BuiltinSshBackend.cpp](../src/core/BuiltinSshBackend.cpp#L111) 的 111、241、305 行分别处理出站连接、跳板监听和连接接收。当前 SDK 未提供代码直接使用的 `SOCK_CLOEXEC` 和 `accept4`。正式修复应集中封装平台差异，在支持的系统上保留原子设置方式，回退路径检查错误，并考虑与其他线程启动子进程时的描述符继承竞争。
2. [SshCommandBuilder.cpp](../src/core/SshCommandBuilder.cpp#L241) 将原始值拼入 `-o ControlPath=…`。本机 Qt 运行目录含 `Library/Application Support`。即使进程参数已分开传递，OpenSSH 仍会解析选项内部的空格，报 `keyword controlpath extra arguments at end of line?`。副本 B 复用文件内已有的 `quoteConfigValue()`。终端和系统 SFTP 共用此构造逻辑，建议同时验证两者。
3. [SftpClient.cpp](../src/core/SftpClient.cpp#L137) 的正则能匹配目录行，但把第 8 个捕获组直接作为文件名。实测得到 `/tmp/zerminal-system-sftp-test.txt`，而[测试](../tests/test_builtinssh_integration.cpp#L535)和面板期待 `zerminal-system-sftp-test.txt`。正式实现应区分远端完整路径和显示名，覆盖相对名、绝对路径、空格、符号链接及目录项。副本 C 只验证了当前测试样本。

### macOS 打包结果

对副本 A 执行 [package-macos.sh](../scripts/package-macos.sh)。脚本返回 0，Info.plist 格式检查、临时签名校验和默认 Cocoa 平台的 `--version` 均通过。包内仅有 Cocoa 平台插件，不能直接用 `offscreen` 启动该包。上述离屏测试用的是部署前的开发构建。

- `macdeployqt` 报告 QtPdf、QtSvg、QtVirtualKeyboard 及部分图像依赖的 rpath 解析错误。主程序能输出版本号，尚不能证明所有插件在独立机器上可加载。
- 本次 `otool -L` 显示主程序的 `libcrypto.3.dylib`、`libssh2.1.dylib` 已指向包内 Frameworks，且文件存在。这与 [MACOS.md](MACOS.md) 中对这两个库的预期不同。应以实际产物的依赖检查和干净机器启动结果作为发布依据。

## 2. 代码地图

基线包含 57 个 `src/` 文件。按 `wc -l` 统计，核心层 8,047 行，界面层 C++ 10,942 行，入口 157 行，合计 19,146 行。另有 4 份 Designer 表单和 2,419 行 C++ 测试。这些数字包含注释和空行，用于定位维护范围。

| 关注点 | 建议从这里读起 | 职责与边界 |
| --- | --- | --- |
| 构建与资源 | [CMakeLists.txt](../CMakeLists.txt)、[resources.qrc](../resources/resources.qrc) | `zerminal_core` 为静态库，链接 Qt Core/Gui、OpenSSL Crypto、libssh2 和线程库。应用层增加 Widgets、表单及嵌入资源。非 Apple 平台额外链接 util |
| 数据与配置 | [Models.h](../src/core/Models.h)、[ConfigStore.cpp](../src/core/ConfigStore.cpp#L356) | `AppConfigData` 汇总设置、主机、跳板与布局。按 ID 引用主机，加载和主窗口保存前均规范化 |
| 启动与布局 | [main.cpp](../src/main.cpp#L107)、[MainWindow.cpp](../src/ui/MainWindow.cpp#L897)、[TabPage.cpp](../src/ui/TabPage.cpp#L242)、[Pane.cpp](../src/ui/Pane.cpp#L461) | 解析启动参数、选择启动路径、管理标签、递归构建分屏树。每个 Pane 管理一个 TerminalView 和可选的 SFTP 侧栏 |
| 计划与执行 | [SessionLauncher.cpp](../src/core/SessionLauncher.cpp#L256)、[PtyProcess.cpp](../src/core/PtyProcess.cpp#L108)、[BuiltinSshBackend.cpp](../src/core/BuiltinSshBackend.cpp#L655) | 将会话请求解析为启动参数。PTY 负责本地子进程，内置后端在线程中建立连接和驱动 I/O |
| 终端行为 | [TerminalEmulator.cpp](../src/core/TerminalEmulator.cpp#L244)、[TerminalView.cpp](../src/ui/TerminalView.cpp#L263) | 模拟器负责解码、控制序列与屏幕状态。视图负责通道生命周期、绘制、选择、输入法和按键编码 |
| 文件传输 | [SftpClient.h](../src/core/SftpClient.h)、[SftpClient.cpp](../src/core/SftpClient.cpp#L193)、[SftpPanel.cpp](../src/ui/SftpPanel.cpp#L157) | 面板通过统一异步接口获取目录、操作结果和进度。系统客户端和内置客户端分别处理传输 |
| 编辑与外观 | [SettingsDialog.cpp](../src/ui/SettingsDialog.cpp)、[Editors.cpp](../src/ui/Editors.cpp)、[Theme.cpp](../src/ui/Theme.cpp) | 管理设置及主机编辑。主题通过全局样式表和变更信号更新，终端网格由视图自绘 |
| 凭据与交互 | [CredentialVault.cpp](../src/core/CredentialVault.cpp#L201)、[MainWindow.cpp](../src/ui/MainWindow.cpp#L800) | 保险库执行密钥派生和加解密，主窗口决定解锁、读取或弹窗，系统 OpenSSH 自行认证 |

## 3. 核心运行路径

### 从启动到第一个字符

```text
main → ConfigStore::load → MainWindow::performStartup
  ├─ --profile 指定主机
  ├─ 按配置恢复已保存的标签与分屏
  └─ 新建本地终端
             ↓
SessionRequest → SessionLauncher::create → LaunchSpec
             ↓
MainWindow → TabPage → Pane → TerminalView::startSession
                                ├─ PtyProcess → 本地 Shell 或系统 ssh
                                └─ BuiltinSshBackend → libssh2 工作线程
两路输出 → onBackendData → TerminalEmulator::feed → contentChanged → update → paintEvent
键盘与输入法 → TerminalView 编码 → writeRaw → 当前通道
```

- **配置和运行实例各有生命周期。** `SessionRequest` 只存本地标志和主机 ID。`LaunchSpec` 固化本次连接参数，并通过 `keepAliveFiles` 持有跳板临时配置。新建、分屏、重连都会重新解析请求。重连会释放旧通道并重置模拟器。
- **状态含义取决于后端。** 本地与系统 SSH 在 PTY 进程启动后进入 `Running`，此时系统 SSH 可能仍在等待认证。内置 SSH 先进入 `Starting`，收到连接信号或数据后进入 `Running`。SFTP 是否就绪需要面板单独判断。
- **渲染和输入相互影响。** 模拟器增量解码 UTF-8，维护主屏、备用屏和回滚历史，解析 CSI/OSC 等序列。视图读取光标、鼠标和括号粘贴模式编码输入。终端查询的应答经 `replyGenerated` 回写通道。排查乱码先看 `feed` 和字符宽度，排查按键先看 [encodeKey](../src/ui/TerminalView.cpp#L822)，排查显示再看 [paintEvent](../src/ui/TerminalView.cpp#L1409)。

### 双 SSH 后端

| 行为 | 系统 OpenSSH，默认 | 内置 libssh2 |
| --- | --- | --- |
| 会话 | `forkpty` 加 `execve` 启动系统 ssh，Qt 使用 `QSocketNotifier` 读写 | 每次启动创建工作线程，连接建立后以 8 ms 定时器驱动交互通道 |
| 跳板 | 临时配置为每跳建立别名，使用 `-J` | 逐跳握手、校验主机密钥、认证，再经 direct-tcpip 通道与 Relay 转发 |
| 凭据 | 由系统客户端和终端交互处理 | Agent、公钥、密码。主线程处理指纹和凭据提示，可访问保险库 |
| SFTP | 系统 `sftp -b -`，队列串行启动进程，尝试通过同一 ControlPath 复用认证。无可用共享连接时批处理无法交互输密码 | 创建独立后端和连接，复用连接计划与提示机制。阻塞式传输在工作线程执行 |
| 进度 | 上传轮询远端文件大小，下载轮询本地文件大小 | 根据实际读写字节上报 |

终端通过 OSC 7 或 OSC 1337 上报工作目录。[打开侧栏](../src/ui/MainWindow.cpp#L635)时把当前值作为首次目录请求，读取失败可回退到远端主目录。面板打开后不会随每次 Shell 切换目录自动导航。

### 保存与恢复

配置路径按 `--config-dir`、`ZERMINAL_CONFIG_DIR`、绝对路径的 `XDG_CONFIG_HOME/zerminal`、平台默认目录依次选择。macOS 默认使用 `~/Library/Application Support/zerminal`，Linux 使用 `~/.config/zerminal`。

- `config.json` 保存偏好、主机、跳板和布局。加载失败时入口尝试改名备份，随后使用默认值。布局变更经 700 ms 单次定时器合并写入，关闭窗口时立即保存。[保存实现](../src/core/ConfigStore.cpp#L715)使用 `QSaveFile`，提交后尝试设置文件权限为 0600。目录通过 `mkpath` 创建，代码未显式强制 0700。
- [布局规范化](../src/core/ConfigStore.cpp#L470)保留最多 32 个标签、跨标签合计 64 个窗格、根深度为 0 时最多到深度 16。无效主机引用会被裁剪，仅余一个子节点时折叠分屏。这些是保存与恢复的限制，创建窗格时未见相同上限。
- 恢复的是布局和会话请求。进程、远端登录状态、终端输出和回滚历史都需要重新建立。关闭自动重连时，SSH 窗格显示断开占位。开启时，内置 SSH 按队列依次启动，减少多个凭据弹窗重叠。
- `vault.json` 独立保存内置 SSH 的凭据。新建时使用 PBKDF2-HMAC-SHA256 迭代 210,000 次，数据用 AES-256-GCM 加密。保险库操作即时生效。主机密钥记录另存于 known_hosts，内置后端默认读取 `~/.ssh/known_hosts`。

## 4. 风险与改进顺序

下表区分已经复现的行为与代码推断。优先级依据为是否阻塞构建、是否可能影响文件或连接目标，以及用户能否自行恢复。

| 优先级 | 证据与影响 | 处理方式与验收条件 |
| --- | --- | --- |
| P0 | **已复现**。macOS 构建被套接字接口阻塞，随后系统 SFTP 被路径解析阻塞 | 按第 1 节逐项修复。用干净构建目录在 macOS 实机编译，启用本地 sshd 执行 7 个目标，检查日志无跳过。Linux 同步回归 |
| P1 | **静态走读**。[内置下载](../src/core/BuiltinSshBackend.cpp#L1506)直接截断目标，失败或取消时删除该路径。若原有同名文件，旧内容可能丢失。[上传](../src/core/BuiltinSshBackend.cpp#L1420)也直接截断远端文件。[多文件下载](../src/ui/SftpPanel.cpp#L697)只选目录 | 统一同名冲突提示。下载先写同目录临时文件，成功后提交，上传按服务端能力采用临时名再重命名。以已有文件为样本，验证中断、取消、磁盘写入失败后旧内容仍在 |
| P1 | **静态走读**。编辑主机保留 ID。[打开 SFTP](../src/ui/MainWindow.cpp#L635)读取最新配置，运行中的终端仍使用旧参数。反过来，[重连终端](../src/ui/Pane.cpp#L681)也未重建已有侧栏。两者可能指向不同主机 | 窗格保留实际连接的目标、用户、端口、跳板和后端快照。变更后提示重连，重连时同步处理已有传输和面板。用 A、B 两个测试端点验证编辑前后上传目标与显示一致 |
| P1 | **静态走读**。[工作线程](../src/core/BuiltinSshBackend.cpp#L615)阻塞等待主线程提示。[析构清理](../src/core/BuiltinSshBackend.cpp#L811)在调用线程依次等待 6 秒、1.5 秒，超时后调用 `terminate()` 再等 0.5 秒。提示和关闭相遇时可能卡住界面 | 将提示改为可取消的异步请求，在线程退出后清理对象。补测握手中、等待输入中、传输中关闭窗格及连续重连，确认界面仍能处理事件 |
| P2 | **离屏已复现**。`--no-restore` 跳过读取布局，但 [saveNow](../src/ui/MainWindow.cpp#L1052)仍以当前标签覆盖旧布局。`--profile` 也走相同保存路径，后者为代码推断 | 明确临时启动是否应写回布局。若需保留上次工作区，拆分偏好和布局写入。若沿用现状，在命令行帮助说明副作用 |
| P2 | **实现与现有测试确认**。[resize](../src/core/TerminalEmulator.cpp#L258)调整主屏、备用屏及每一条历史行。缩窄会裁掉右侧字符，[现有用例](../tests/test_terminalemulator.cpp#L432)也接受放宽后不恢复。高回滚量下的耗时尚未测量 | 先明确缩放时是否需要保留历史文本。为窄宽往返、宽字符和软换行增加样本，比较默认 5,000 行与上限 200,000 行下的耗时和内存 |
| P2 | **静态走读**。[buildBuiltinPlan](../src/core/SessionLauncher.cpp#L143) 和 [create](../src/core/SessionLauncher.cpp#L256)各自组装内置计划，主窗口又为 SFTP 查询跳板 | 集中解析主机与跳板，复用同一个计划构造函数。为相同配置下终端与 SFTP 的目标、跳板顺序、认证方式、超时和 known_hosts 写一致性测试 |

## 5. 后续开发与回归入口

直接执行 CMake 时优先找 Qt 6，再回退 Qt 5。[构建脚本](../scripts/build.sh)在 macOS 默认 Qt 6，在 Linux 默认 Qt 5。Linux 默认套件依赖脚本下载并解包 deb，使用其他环境可指定 `ZERMINAL_QT_MAJOR` 和 `ZERMINAL_QT_PREFIX`。切换工具链时建议更换构建目录。

```bash
# 在仓库根目录执行。原始提交在本机的第一步会遇到第 1 节所列编译错误。
export ZERMINAL_BUILD_DIR="$PWD/build-review"
./scripts/build.sh

# 以下步骤要求编译已成功。先运行常规测试，再单独查看集成用例结果。
./scripts/test.sh
ZERMINAL_TEST_SSHD=/usr/sbin/sshd ctest --test-dir "$ZERMINAL_BUILD_DIR" -V -R test_builtinssh_integration

# 使用单独的配置目录，避免覆盖已有工作区
./scripts/run.sh --config-dir "$(mktemp -d)" --no-restore
```

[测试定义](../tests/CMakeLists.txt)的 7 个目标都链接核心库和 Qt Test，没有链接窗口实现。当前仓库未见持续集成配置。建议把以下检查作为后续合并前的回归基线。

1. **每次提交**运行配置、SSH 参数、启动计划、VT、PTY 和保险库测试。为含空格的路径、绝对路径目录输出增加无需 sshd 的固定输入样本。
2. **每个平台**至少设置一个实际运行 SSH 集成的任务。检查 `SKIP` 和业务用例名，单看 CTest 返回码会遗漏跳过。测试中的固定 `/tmp/zerminal-*` 传输路径应改为每次运行独立目录，避免并行冲突和残留。
3. **界面回归**从本地分屏、保存、重启、重连和关闭开始，补测终端与 SFTP 目标同步。macOS 再用原生环境验证 Command 与 Control 分流、菜单焦点和退出行为。
4. **发布前**检查包内依赖、签名、插件加载及干净机器运行。将实机结论回填到 [架构说明](ARCHITECTURE.md)、[macOS 说明](MACOS.md) 和 [README](../README.md)，注明验证版本与范围。
