# Zerminal 工程走读报告

| 项目 | 本次基线 |
| --- | --- |
| 审阅日期 | 2026-12-16（Asia/Shanghai） |
| 源码 | `master` / `dcb186995b90e6b4432ffe4708281f7201a3fdfb`，走读开始时工作区干净 |
| 应用版本 | `0.1.0`，从 [CMake 项目版本](../CMakeLists.txt#L3)生成；本机程序实际输出同一版本 |
| 范围 | 构建、配置、会话恢复、终端、SSH/跳板机、SFTP、UI 和测试；重点审查 [BuiltinSshBackend.cpp](../src/core/BuiltinSshBackend.cpp) |
| 证据口径 | 「实测」指本次 Linux 构建或运行结果；「代码观察」来自当前源码，不等同于故障复现；以前的 macOS、Sanitizer 结果单独标注 |

[旧工程分析](PROJECT_ANALYSIS.md)保留的是 `14c26d6` 的历史基线，不应把其中的构建结论和行号直接套到本版本。走读期间 `HEAD` 前进到 `d49c575`，该提交只更新 `.gitignore`，不改变本报告审阅或验证的源码。此前取消的 MCP 功能不在当前构建和测试范围内。

## 1. 结论

Zerminal 是面向 Linux 和 macOS 的 C++17 / Qt Widgets 桌面终端。产品的关键设计是**用统一的终端视图和自研 VT 引擎，驱动本地 Shell、系统 OpenSSH 与内置 libssh2 三种会话**。会话可分屏、重连和恢复布局，SSH 窗格另有文件传输侧栏；SFTP 和终端复用部分启动、认证逻辑，但并非总是同一条 SSH 连接。

**本次实测：Linux / Qt 5 构建成功，19 个 CTest 目标全部通过。** 其中内置 SSH 集成测试实际运行了本机回环 `sshd`，覆盖直连、两级跳板、两种 SFTP 实现、连接共享和进度。通过不等于验证了生产主机、远端交互式 PTY 或 macOS 原生 UI。

当前优先事项不是拆大文件，而是**保证同一窗格的终端和 SFTP 指向同一目标，以及传输失败或重名时不损坏已有文件**。高级搜索让跨目录同名的批量下载更容易出现，也放大了无分页目录读取的内存和 UI 成本。

## 2. 工程分层与代码地图

[CMakeLists.txt](../CMakeLists.txt#L52) 将项目拆为三个目标：`zerminal_core` 静态库、`zerminal_ui` 对象库和 `zerminal` 可执行文件。核心链接 Qt Core/Gui、OpenSSL Crypto、libssh2 和线程库；UI 附加 Qt Widgets、Designer 表单和 [Qt 资源](../resources/resources.qrc)。界面测试链接真实的 UI 对象库，不另外复制一份窗格实现。当前有 27 个生产 `.cpp` 文件（18,570 行，含注释与空行），19 个测试 `.cpp` 文件（4,351 行）。

| 区域 | 入口 | 责任边界 |
| --- | --- | --- |
| 应用编排 | [main.cpp](../src/main.cpp#L72)、[MainWindow.cpp](../src/ui/MainWindow.cpp#L93) | Qt 初始化、读取配置、标签/窗格编排、连接与重连、关闭确认和保存布局 |
| 会话模型与启动 | [Models.h](../src/core/Models.h#L89)、[SessionLauncher.cpp](../src/core/SessionLauncher.cpp#L256)、[SshCommandBuilder.cpp](../src/core/SshCommandBuilder.cpp#L322) | 把稳定的会话请求解析成当前连接的参数与资源；OpenSSH 路径生成参数、跳板配置、复用套接字路径 |
| 进程与终端 | [PtyProcess.cpp](../src/core/PtyProcess.cpp#L152)、[TerminalEmulator.cpp](../src/core/TerminalEmulator.cpp#L244)、[TerminalView.cpp](../src/ui/TerminalView.cpp#L264) | PTY I/O、VT 状态机、自绘终端网格、按键与剪贴板转换 |
| 内置 SSH 与连通性测试 | [BuiltinSshBackend.cpp](../src/core/BuiltinSshBackend.cpp#L755)、[SshConnectionTester.cpp](../src/core/SshConnectionTester.cpp#L139) | libssh2 连接、交互式提示、逐跳转发与关闭；设置页独立发起按后端区分的连接测试 |
| 文件操作 | [SftpClient.h](../src/core/SftpClient.h)、[SftpClient.cpp](../src/core/SftpClient.cpp#L196)、[SftpPanel.cpp](../src/ui/SftpPanel.cpp#L183) | 双后端异步接口；侧栏做目录导航、搜索、文件级上传/下载和进度展示 |
| 持久化与凭据 | [ConfigStore.cpp](../src/core/ConfigStore.cpp#L357)、[CredentialVault.cpp](../src/core/CredentialVault.cpp#L201)、[ShortcutModel.h](../src/core/ShortcutModel.h#L28) | 配置兼容与校验、布局快照、加密保险库、快捷键默认值与冲突检测 |
| UI 基础设施 | [TabPage.cpp](../src/ui/TabPage.cpp#L424)、[HomePage.cpp](../src/ui/HomePage.cpp)、[Theme.cpp](../src/ui/Theme.cpp)、[ZDialog.cpp](../src/ui/ZDialog.cpp#L181) | 分屏树、空工作区首页、主题、自绘控件及系统对话框适配 |

```mermaid
flowchart LR
    Entry["应用入口"] --> Window["MainWindow：配置、标签和恢复"]
    Config["ConfigStore / vault.json"] --> Window
    Window --> Launcher["SessionRequest → LaunchSpec"]
    Window --> Pane["TabPage / Pane"]
    Launcher --> View["TerminalView"]
    Pane --> View
    View <-->|终端字节| Pty["PtyProcess：Shell 或系统 ssh"]
    View <-->|终端字节| Builtin["BuiltinSshBackend：libssh2"]
    View <-->|屏幕网格与应答| VT["TerminalEmulator"]
    Pane --> SFTP["SftpPanel → SftpClient"]
    SFTP --> SystemSFTP["SystemSftpClient：系统 sftp"]
    SFTP -->|独立会话| Builtin
```

## 3. 从应用启动到终端画面

1. [入口](../src/main.cpp#L108)解析 `--config-dir`、`--profile`、`--no-restore`，加载配置。配置损坏时尝试重命名备份，再用默认值启动。[启动选择](../src/ui/MainWindow.cpp#L1104)依次处理指定 SSH 主机、恢复布局、显示首页。**当前无可恢复标签时显示首页，不会自动启动不需要的本地 Shell。**
2. 打开标签、拆分、重连，都走 `SessionRequest → SessionLauncher → LaunchSpec`。[SessionRequest](../src/core/Models.h#L89)只记录本地模式或主机 ID；[LaunchSpec](../src/core/Models.h#L180)保存实际命令、环境、工作目录、内置连接计划，以及维持临时 OpenSSH 配置生存期的引用。运行实例和可编辑主机配置有不同生命周期。
3. [TabPage](../src/ui/TabPage.cpp#L424)用递归 `QSplitter` 组成分屏树。移窗格时冻结视图网格，避免中间几何尺寸裁切回滚缓冲区；[布局序列化](../src/ui/TabPage.cpp#L737)保存方向、尺寸和叶子请求，不保存终端输出或进程状态。
4. [PtyProcess](../src/core/PtyProcess.cpp#L152)在父进程准备参数，再用 `forkpty + execve` 启动本地 Shell 或系统 `ssh`；Qt socket notifier 做 I/O。[内置终端](../src/ui/TerminalView.cpp#L264)则订阅 libssh2 的输出信号。两者共同进入 [TerminalEmulator::feed](../src/core/TerminalEmulator.cpp#L244)，增量解码 UTF-8，解析 CSI/OSC，维护屏幕、备用屏、光标和回滚历史。
5. [绘制](../src/ui/TerminalView.cpp#L1444)由 Qt Widgets 逐行绘制网格，不依赖浏览器或外部终端控件；输入走[键盘编码](../src/ui/TerminalView.cpp#L831)，再写回对应通道。Tab 补全避免被 Qt 焦点遍历拦截；剪贴板支持 bracketed paste、右键粘贴，Shift+右键保留菜单。OSC 7/1337 上报的工作目录只是远端 Shell 提供的信息，不是网络端点身份。

会话恢复通过 [MainWindow](../src/ui/MainWindow.cpp#L1179)重建标签和窗格；禁用 SSH 自动重连时显示可重连的占位窗格，内置 SSH 自动恢复时[逐个启动](../src/ui/MainWindow.cpp#L1209)，以减少认证弹窗重叠。布局更改一般经 700 ms 定时器合并保存，退出再保存。当前[关闭确认](../src/ui/MainWindow.cpp#L596)只依赖[本地 PTY 前台进程组检测](../src/core/PtyProcess.cpp#L422)；[SSH 不计入本地忙碌状态](../tests/test_closeconfirm.cpp#L175)，界面无法从本地进程组判断远端作业。

## 4. SSH 重点走读

### 双后端与设置页测试

| 维度 | 系统 OpenSSH（默认） | 内置 libssh2 |
| --- | --- | --- |
| 交互终端 | `ssh` 进 PTY；依赖系统客户端的配置和协商能力 | 在进程内开 SSH 通道，按需申请远端 PTY，后续非阻塞 I/O |
| 跳板 | 配置好的跳板链转为临时 `ssh_config` 与 `ProxyJump`；支持继承系统/用户 ssh 配置 | 逐跳握手、主机密钥校验和登录；`direct-tcpip` 与本地 relay 拼成链 |
| 认证 | 系统客户端负责，包括其支持的密码、Agent 和键盘交互 | Agent、公钥文件、密码；自动模式按可用的 Agent → 已配置密钥 → 密码尝试，提示可接入保险库 |
| 连通性测试 | [测试器](../src/core/SshConnectionTester.cpp#L273)用 `QProcess` 以 `BatchMode=yes` 连接，并执行固定的远端 `true`；不是纯 TCP 探测。识别非交互认证或主机校验失败时提示用户走正常终端 | [测试器](../src/core/SshConnectionTester.cpp#L233)走实际内置启动路径，建立远端 Shell 通道后返回成功并清理；用户应答期间暂停测试定时器 |

跳板记录本身没有独立后端。[跳板测试选择](../src/core/SshConnectionTester.cpp#L164)优先考虑引用它的主机：存在 OpenSSH 引用时用 OpenSSH；仅被内置主机引用时用内置；未引用时默认 OpenSSH，显式密码认证例外。**单测某个跳板不等价于验证经过它的完整目标链**，也不验证 SFTP 子系统是否可用。真实问题应区分 DNS/TCP、握手、主机信任、认证、PTY/Shell、SFTP 等阶段。

### 内置后端的并发和资源边界

- **会话和线程。** [startWorker](../src/core/BuiltinSshBackend.cpp#L755)为每次终端或 SFTP 会话创建一个 Qt 工作线程；界面以排队信号下发写入、窗口尺寸和文件操作，worker 线程发回输出和状态。前端与 worker 共享[取消/确认/输出计数状态](../src/core/BuiltinSshBackend.cpp#L45)，不再由界面持有必须同步销毁的 worker 裸指针。
- **跳板所有权。** [connectAll](../src/core/BuiltinSshBackend.cpp#L1293)对每跳做 TCP/SSH 握手、主机验证、认证，然后在该连接开转发通道。每个 [Relay](../src/core/BuiltinSshBackend.cpp#L325)持有独立线程和只接受一条连接的回环监听，下一跳连其本地端口；上游 SSH 会话/转发通道在转发期间由该 relay 使用。每方向缓冲设 512 KiB 阈值。N 跳会话除了一个 Qt worker，还会使用 N 个 relay 线程，做高并发测试时应把它们一起计入成本。
- **主机信任与交互。** [verifyHostKey](../src/core/BuiltinSshBackend.cpp#L940)从已有 `known_hosts` 进行匹配，不匹配直接拒绝；未记录时提供 SHA-256 指纹并请求确认，可选择保存。[ask](../src/core/BuiltinSshBackend.cpp#L709)发送提示后在 worker 等待共享响应；取消会唤醒等待，晚到的应答被丢弃。当前内置实现不支持 keyboard-interactive/OTP，所需会话应走系统 OpenSSH。
- **读写与关闭。** [pump](../src/core/BuiltinSshBackend.cpp#L1709)以 8 ms 定时器驱动终端，单次读取预算 64 KiB，尚未由界面消费的输出最多 256 KiB；界面消费后归还预算。关闭先标记取消并对已登记套接字做 `shutdown` 以唤醒阻塞调用，真正的 `close` 由 worker 执行。[清理](../src/core/BuiltinSshBackend.cpp#L1799)先关闭最终 Shell/SFTP 与会话，再逆序停 relay、释放通道并关闭节点文件描述符。没有异步强制终止线程。
- **边界。** 以上背压仅覆盖**内置终端的输出**，不是整进程内存上限。输入是 Qt 排队的写请求，[worker 输入缓冲](../src/core/BuiltinSshBackend.cpp#L1685)的 16 MiB 阈值检查发生在追加之前，单块和队列总量仍可超出该阈值。另一个边界是 [DNS 解析](../src/core/BuiltinSshBackend.cpp#L178)用阻塞 `getaddrinfo`，发生在 TCP 超时计时前；取消能解除界面对 worker 的等待，但不能保证立即结束 DNS 查询。

## 5. SFTP、配置与依赖

### 文件传输与搜索

- [面板启动](../src/ui/MainWindow.cpp#L828)从窗格的主机 ID 解析后端和跳板；初始路径优先用远端终端上报的绝对目录，首次失败按序回退到远端主目录、`/`，不会反复重试同一路径。
- [SystemSftpClient](../src/core/SftpClient.cpp#L249)使用系统 `sftp -b -` 和进程队列。若已存在匹配的 OpenSSH `ControlPath`，可复用连接和认证；没有时走批处理直连，无法弹出交互密码提示。目录条目来自 `ls -l` 文本解析，进度通过文件大小轮询估计。[Libssh2SftpClient](../src/core/SftpClient.cpp#L196)创建独立 SSH/SFTP 连接，复用计划和提示机制，并按实际传输字节上报。
- 普通筛选只作用于已显示目录。[高级搜索](../src/ui/SftpPanel.cpp#L756)支持包含、Glob、正则；可在当前目录或子树运行。它按一个目录一个请求遍历，不跟随符号链接目录，在根目录失败时停止，子目录失败时汇总。结果同时保留相对显示路径与真实远端路径，[条目操作](../src/ui/SftpPanel.cpp#L1086)按值保存路径等元数据，避免目录更新后引用已删除 UI 条目。
- 目录和文件传输是不同功能：可以浏览目录、新建或删除空目录，可以批量传输文件，当前不支持递归下载整个目录。

### 配置、凭据和平台

- 配置目录依次由 `--config-dir`、`ZERMINAL_CONFIG_DIR`、绝对路径的 `XDG_CONFIG_HOME/zerminal` 或[平台默认路径](../src/core/ConfigStore.cpp#L261)决定。`config.json` 当前写出格式版本 2，保存外观、终端、SSH、窗口、主机/跳板、快捷键和会话布局。加载时校验和清理引用；[布局限额](../src/core/ConfigStore.cpp#L184)为最多 32 个标签、64 个窗格，根深度按 0 计允许到 16。配置文件使用 `QSaveFile` 写入，提交后尝试限制权限为仅所有者读写。
- [凭据保险库](../src/core/CredentialVault.h#L11)独立于普通配置：PBKDF2-HMAC-SHA256（新建默认 210,000 次）与 AES-256-GCM；口令不写入普通配置，仅内置后端使用此存储。OpenSSH 凭据由系统客户端掌控，`known_hosts` 也独立于保险库。
- [构建](../CMakeLists.txt#L19)默认先找 Qt 6，再回退 Qt 5；Qt 版本差异由 [QtCompat.h](../src/core/QtCompat.h)与平台条件编译收敛。Linux 使用本地 PTY、`libutil` 和自绘窗口框架；macOS 保留系统标题栏和原生菜单，应用包由 [package-macos.sh](../scripts/package-macos.sh)部署 Cocoa、依赖和第三方许可证。Linux 脚本可使用仓库本地依赖套件；CMake 还是以机器/套件里实际解析到的库为准。当前 CMake 自始就查找 Qt Test，即使关闭测试目标也还有该组件依赖。

## 6. 本次验证与未覆盖范围

本机：Linux x86-64，Qt 5.12.12，GCC 9.3.0，CMake 3.16.3，Ninja 1.10.0，Release。系统 OpenSSH 8.2p1，运行链接的系统 libssh2 1.8.0 使用 libgcrypt 1.8.5；项目同时链接 OpenSSL 1.1.1 系列的 Crypto。CMake Tools 构建成功，程序离屏执行版本查询返回 `zerminal 0.1.0`。

| 验证项 | 结果 | 说明 |
| --- | --- | --- |
| [核心及 GUI 测试](../tests/CMakeLists.txt#L9) | **19 / 19 通过，CTest 目标无跳过** | GUI 为 offscreen。涵盖配置、终端、PTY、保险库、快捷键、标签、分屏、关闭确认、搜索和弹窗尺寸 |
| [SSH/SFTP 集成](../tests/test_builtinssh_integration.cpp#L171) | 已启用并通过 | 使用仓库可用的本地 `sshd`，只监听回环地址，创建临时密钥。覆盖 known_hosts、两级转发、两种 SFTP、ControlMaster 复用和进度 |
| [设置页连通性测试](../tests/test_sshtester.cpp#L157) | 通过 | OpenSSH 成功、失败、需交互分支和跳板批处理用受控替身验证；内置路径包含连接失败测试。真实 SSH 传输由另一套集成测试覆盖 |
| macOS / Qt 6 / 发布包 | 本次未运行 | [macOS 说明](MACOS.md#L174)有历史 arm64 / Qt 6.12.1 结果，不代替当前提交的验证；此处也未验证 Intel 或干净机器安装 |
| 内存检查 | 本次未重跑 Sanitizer | 前一轮在 `b645031` 验证相关修改时，ASan/UBSan 未报越界或释放后使用；SSH 集成的 libgcrypt 泄漏为 7,074 字节、48 次分配，修改前对照相同。它是历史残留，不是本次构建新增或已修的证据 |

集成测试[显式关闭远端 PTY](../tests/test_builtinssh_integration.cpp#L115)，不能据此宣称真实远端 PTY 上的窗口尺寸同步、TUI 和交互认证已验证。也未覆盖生产主机、超大目录压力、连接大量连续取消或传输中磁盘写失败。当前 Git 未见已提交的 CI 工作流定义；本报告记录的是本机回归，不是持续集成保证。

## 7. 改进优先级

下列均为**当前代码观察**，未在生产主机触发。P1 优先解决文件与连接目标的正确性，P2 强化资源边界与诊断。

| 优先级 | 现状及影响 | 建议与验收 |
| --- | --- | --- |
| **P1** | **终端和 SFTP 可能指向不同主机。** [打开 SFTP](../src/ui/MainWindow.cpp#L828)按 ID 读取最新主机配置；已经运行的终端仍按原计划连接。[重连](../src/ui/MainWindow.cpp#L803)重建终端，[窗格启动](../src/ui/Pane.cpp#L685)不对已有 SFTP 面板做同一端点校验。编辑地址、账户、后端或跳板后，同一窗格两侧可能操作不同目标。 | 为活动窗格保存已连接端点与跳板链快照，SFTP 从该快照构造；若重连导致目标变更，先处理面板及在途文件任务，再切换。验收：用两个本地测试端点覆盖编辑、重连、侧栏重开，校验标签与实际传输目标一致。 |
| **P1** | **传输不是原子写入，跨目录同名会碰撞。** [内置下载](../src/core/BuiltinSshBackend.cpp#L1561)直接截断本地目的文件，失败或取消[删除该路径](../src/core/BuiltinSshBackend.cpp#L1609)；[上传](../src/core/BuiltinSshBackend.cpp#L1474)直接截断远端文件。高级搜索中的不同目录可包含同名文件，[批量下载](../src/ui/SftpPanel.cpp#L1139)都用文件基本名写入同一个目标目录。 | 批次提交前检测重名和已有文件冲突；本地先写同目录临时文件，完成后提交，远端在服务器支持下用临时名后重命名。验收：已有文件、同名结果、取消、断线和写失败均不得静默覆盖或删掉原内容。 |
| **P2** | **高级搜索与目录清单没有总量预算。** [遍历逻辑](../src/ui/SftpPanel.cpp#L787)串行请求，累计目录队列和命中结果，完成后一次性填充树；[停止](../src/ui/SftpPanel.cpp#L931)通常等当前请求结束。两种后端也会完整收集单目录输出。小目录行为可靠，无法据此推断大树的响应时间或内存占用。 | 增加权衡明确的访问目录数、深度、条目和结果预算；按批展示并标识截断。验收：宽树、深树和慢目录场景中界面仍响应，停止后不再请求下一目录，重开可正常搜索。 |
| **P2** | **SSH 的耗时和输出/输入预算尚不统一。** [DNS](../src/core/BuiltinSshBackend.cpp#L178)不受当前 TCP 连接计时控制，多跳按各阶段执行；[输入队列](../src/core/BuiltinSshBackend.cpp#L1685)没有与输出对等的总字节限额。 | 给连接阶段加结构化错误与统一 deadline；对终端输入设置端到端预算，反馈缓冲满而不是静默丢弃。验收：慢握手、分阶段取消、粘贴大量数据与恢复后，没有悬挂连接或无提示截断。 |
| **P2** | **诊断、启动和 SFTP 的连接计划有多入口。** [终端计划](../src/core/SessionLauncher.cpp#L256)、[内置公共计划](../src/core/SessionLauncher.cpp#L143)、[OpenSSH 测试](../src/core/SshConnectionTester.cpp#L273)和面板各做部分解析。测试按退出状态和英文诊断归类，认证失败、未知密钥和密钥已变更需要更明确的用户提示。 | 共享解析后的端点和跳板计划，测试只覆盖必要的启动选项；在报告状态中区分「已到达服务」「认证完成」「远端 Shell 可启动」。保持主机密钥变化的拒绝语义。 |
| **P2** | **临时启动仍会写回布局。** `--no-restore`/`--profile` 控制的是读取时机，[saveNow](../src/ui/MainWindow.cpp#L1259)仍从当前标签重算 `savedSession`；仅打开首页再退出可能写回空布局。 | 明确该参数是否代表临时工作区，若是则独立保存偏好和布局；验收：普通退出、临时启动和指定主机启动分别符合文档。验证时用独立配置目录避免覆盖日常工作区。 |

建议实施顺序：先做 **端点快照一致性** 与 **无损文件提交**，之后再做 **搜索和连接预算**。后续可以把工作线程编排、跳板转发和 SFTP 文件任务拆成可独立测试的单元；不建议在关键行为缺少回归前，以重排目录为目标重构。
