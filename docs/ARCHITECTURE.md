# zerminal 架构说明

## 分层

zerminal 分为核心层与界面层：

- `src/core/` 不依赖任何自绘 UI，可由测试直接链接：
  - `Models.h`：配置、SSH 主机/跳板机（SSH 主机包含可选显示分组）、SSH 隧道、LaunchSpec、会话布局树等数据结构。
    SSH 会话的 `LaunchSpec` 同时保存启动时解析出的主机、跳板链和 SSH 设置快照，供同一窗格的 SFTP 侧栏复用。
  - `SshDiagnostics.h`：连接诊断共用的跳板/阶段/状态数据模型和显示文本，供连接测试与内置 SSH 进度信号使用。
  - `ConfigStore`：JSON 序列化、规范化/校验、配置目录解析、原子写入与权限控制。Linux 默认配置目录为
    `~/.config/zerminal`，macOS 为 `~/Library/Application Support/zerminal`（可通过环境变量或命令行覆盖）。
  - `SessionLauncher`：将 `SessionRequest` 解析为本地 PTY 或 SSH 启动计划；`buildBuiltinPlan()` 可从任意
    SSH 主机/跳板机配置生成内置 libssh2 连接计划，供内置终端与内置 SFTP 共用。
  - `SshCommandBuilder`：为 OpenSSH 生成命令、参数校验和临时 ssh config（跳板链）。ControlMaster socket 优先使用
    Qt 的运行目录，路径过长时回退到 `/tmp` 下的用户私有目录，以适配 macOS 较短的 Unix socket 路径限制。
    `effectiveControlSharing()` 按实际 `-o`/`-M`/`-S` 顺序解析生效的 ControlMaster/ControlPath，供终端决定
    是否可以等待套接字；`buildJumpAliasProbe()` 使用与目标连接相同的跳板配置块和生成别名构造中间跳探测。
  - `SshConfigImport`：递归读取用户 `~/.ssh/config` 及 `Include`（相对路径按 OpenSSH 规则使用 `~/.ssh`，
    支持通配符），收集具体的 Host 别名，跳过通配符、否定和已有重复项。导入后的主机地址保留为别名，
    因此 HostName/User/Port/IdentityFile/ProxyJump 等继续由系统 ssh 配置解析。
  - `SshConfigResolver`：调用 `ssh -G` 只读解析主机/别名的生效配置，提取 HostName、User、Port、
    IdentityFile、ProxyJump 和 ProxyCommand；主机编辑器用它在“解析”按钮后展示结果，不改变别名存储
    或实际连接命令。
  - `SshQuickConnect`：把 `ssh [选项] [user@]host` 或 `ssh://[user@]host[:port]` 解析成临时 OpenSSH 主机配置；
    保留交互相关选项，目标后的参数合并为远端命令，拒绝不启动终端的选项。
  - `SshTunnelManager`：为配置的 `-L`/`-R`/`-D` 隧道维护后台传输、状态和错误文本。OpenSSH 主机使用
    `ssh -N` 进程，启动时优先通过回调查找与主机/跳板快照匹配的已运行终端 ControlPath 并复用，否则使用
    `BatchMode=yes` 独立连接；进程使用 `ExitOnForwardFailure=yes`。内置 SSH 主机通过
    `BuiltinSshBackend::startTunnel()` 建立 libssh2 会话，交互认证沿用主窗口的提示/保险库流程。
    OpenSSH 认证类错误会标记需要交互认证，供主窗口自动打开终端并重试。停止/关闭窗口时终止进程或取消
    libssh2 会话，并清理 OpenSSH 临时配置。
  - `SshConnectionTester`：为设置页的连接测试运行诊断连接。OpenSSH 主机按跳依次生成带 `BatchMode=yes` 的
    探测：中间跳通过生成的跳板别名连接，并用 `ssh -W <下一跳>:<端口>` 验证认证与转发，不要求在跳板上执行
    命令；最后验证完整跳板链上的目标。因此能指出首个失败的跳板和阶段；
    跳板链使用临时 config 并在跳板块中加入 `BatchMode yes`。测试结果区分本地配置/密钥、主机解析、TCP、
    SSH 握手、主机密钥、身份认证、跳板转发和终端/命令阶段，并单独标记需要交互认证/主机密钥确认的情况。
    内置 SSH 主机通过 `BuiltinSshBackend` 建立连接，并使用 worker 上报的逐跳阶段进度填充同一份报告。
    跳板机测试寻找引用该跳板机的主机后端；被 OpenSSH 主机引用时用 OpenSSH，被仅内置主机引用时用内置 SSH。未引用时默认 OpenSSH，
    只有显式配置密码认证时才使用内置 SSH。内置 SSH 跳板机测试会把 libssh2 目标主机的
    `profile:<id>:*` 保险库键映射为 `jump:<id>:*`，并支持密码、口令和主机密钥提示。
  - `PtyProcess` 在 Windows 由 `PtyProcessWin.cpp` 实现。ConPTY 连接 Shell 或 ssh.exe，
    独立线程读写管道，GUI 定时提取有界的 UTF-8 输出。作业对象负责进程树管理和关闭前的子进程检测。
    Unix 版本由 `PtyProcess.cpp` 通过 `forkpty` 启动本地进程。macOS 使用 `<util.h>`，其他 Unix 使用 `<pty.h>`；程序名在父进程中
    按 `PATH` 解析后通过 `execve()` 启动，不依赖 GNU `execvpe()`。通过 `tcgetpgrp()` 判断 PTY 是否有前台作业，
    供关闭会话前确认。
  - `TerminalEmulator`：自研 VT 引擎（包括 OSC 7 / OSC 1337 工作目录上报）；Qt 5 使用 `QTextCodec`，Qt 6 使用
    可保持跨块状态的 `QStringDecoder` 做 UTF-8 增量解码。
  - `TerminalSearch`：按软换行边界组织逻辑行，扫描回滚历史与当前屏幕，提取可搜索文本并保留字符的
    (行, 列) 映射（兼容宽字符、忽略逻辑行尾部空白、屏蔽隐藏单元格），支持字面量和正则表达式并返回
    跨行的起止行与列范围；无效正则通过错误字符串返回。
  - `QtCompat.h`：集中封装 Qt 5/Qt 6 差异（split 空段枚举、`QFontDatabase` 静态/实例 API、鼠标事件坐标 API 等）。
  - `CredentialVault`：PBKDF2 + AES-256-GCM 保险库。
  - `BuiltinSshBackend` / `SshPrompt`：libssh2 后台线程、认证、多级通道转发、用户隧道（本地/远程/SOCKS）、
    SFTP 操作与交互式提示；
    `SftpTypes.h` 定义目录项和 SFTP 结果数据类型；`SftpClient` 抽象终端面板使用的 SFTP 后端，
    并包含 libssh2 与系统 `sftp` 两种实现。
    `SftpCopyJob` 通过本地临时目录编排远端文件/目录复制：扫描源目录、下载到临时文件、创建目标目录、再上传，
    失败时保留错误信息，并先删除已上传文件、再逆序删除已创建目录，跳过符号链接和特殊文件；
    面板在复制期间屏蔽普通目录刷新并显示分阶段进度；取消时也会回滚本次已创建的目标。
    `SftpEditManager` 负责远程文件编辑会话：使用独立 `SftpClient` 连接下载文件到私有临时目录，
    通过文件/目录监听发现编辑器保存，先重新列出父目录比对远端大小与修改时间，再上传本地快照；
    冲突时询问覆盖，目标消失时询问重新创建，成功后重新读取基线；关闭或连接丢失时清理会话与连接。
  - `SshKeyboardInteractive`：把 libssh2 单轮 keyboard-interactive 提示转换为按 `promptIndex`/`promptCount`
    逐个处理的 `SshPromptRequest`，统一校验提示数量、响应长度和取消状态；OTP 响应不进入保险库。
- `src/ui/` 只处理呈现与用户交互：
  - `MainWindow` 负责窗口/标签/分屏编排、顶栏“配置与连接”选择器、配置应用、会话恢复、钥匙串提示、命令分发。
    macOS 构建额外安装系统菜单栏（文件/编辑/终端/视图/窗口/帮助），并把 About/Preferences/Quit 交给系统应用菜单。
    关闭窗格、标签页、窗口或批量标签页前，会检查 `Pane::hasRunningProcess()`（本地前台作业），
    有运行中进程时弹出确认；取消后保持原状，确认后才执行关闭。SSH 会话不默认确认，
    因为本地进程无法可靠判断远端 shell 的前台作业；WSL 会话同理，其 Linux 前台作业
    无法通过 Windows 作业对象观察。
    快速连接把临时 `SshProfile` 放在内存的 `ephemeralProfiles_` 中；启动、分屏和重连通过
    `launchConfig()` 把这些临时主机加入本次启动配置。它们不写入 `config.json`，保存布局时
    `ConfigStore` 会按有效 profile ID 清理，因此快速连接窗格不会在下次启动时恢复。
    `MainWindow` 还持有 `SshTunnelManager`，向它提供已运行 OpenSSH 终端的 ControlPath 查找回调；
    只有终端运行中、控制套接字存在且主机/跳板连接字段与当前隧道配置一致时才会复用共享连接。
    `MainWindow` 还按窗格维护运行中断线自动重连状态：收到终端的意外退出通知后启动重试定时器，
    在重试成功、手动重连、关闭窗格、关闭窗口或关闭自动重连设置时取消定时器和状态文本。
  - `HomePage` 是 Tabby 风格主界面：居中应用图标、品牌标题、快捷命令卡片（新建本地终端、Windows 上的打开 WSL/配置与连接/设置）
    和底部快捷键/关于/版本栏。没有标签时 `MainWindow` 切换到该页面；打开标签后切回终端，关闭最后一个标签时
    停留在主界面而不关闭窗口。空标签栏会收缩，不再为标签栏保留最小宽度。
  - `TerminalView` 管理 PTY/SSH 生命周期、键盘编码、选择、剪贴板、鼠标报告和绘制；
    流式输出时按模拟器累计的回滚裁剪量平移选区与滚动位置，终端重置、备用屏切换或列宽变化时清理选区；
    它禁用 Qt 的 Tab 焦点遍历，确保 Tab/Shift+Tab 作为终端输入交给 shell 完成补全。
    远端 SSH 会话在认证完成前保持 `Starting` 状态：OpenSSH 按生效配置等待终端 ControlMaster 控制套接字，
    内置 SSH 等待后端 `connected()`，期间把内置后端的逐跳进度写入 `connectionStatusText()`。OpenSSH 的
    共享被禁用或无法确认时使用 `Unknown` 状态，明确显示“连接状态未知”，会话仍可正常交互。
    远端 SSH 首次可用时发出 `sessionEstablished()`；非零/异常退出时发出
    `sessionEndedUnexpectedly(wasEstablished)`。自动重连等待文本通过
    `autoReconnectStatus()` 与 `connectionStatusChanged()` 提供给 Pane 状态栏和恢复横幅。
    终端查找状态由 `TerminalView` 维护（匹配列表、当前项、滚动定位和绘制高亮），内容变化后经短定时器
    防抖刷新；`TerminalSearchBar` 通过其信号更新匹配计数、正则错误和显示下一个/上一个。
  - `Pane` 是终端 + 精简控制条 + 连接状态横幅；`TabPage` 使用 `QSplitter` 维护分屏树。
    状态栏固定在窗格顶部，搜索栏作为独立布局行放在终端/SFTP 分隔器上方，两者都不覆盖终端文字；通过窗格右键或
    `find` 快捷键打开，关闭后焦点回到终端。
    连接建立期间状态栏显示连接进度文本而不是覆盖终端，避免遮挡认证提示；退出或断线后由横幅提供重连/关闭。
    顶部状态栏显示连接标签（SSH 为 `user@host:port`，本地终端为本机 `user@host`）、状态点，
    可用空间足够时显示终端列数与行数。每个窗格都有重连按钮，关闭窗格按钮和最大化/还原按钮仅在分屏时显示；重连点击后由 `MainWindow::onReconnectRequested()` 重建当前会话，运行中点击
    会先释放旧会话再启动新会话。分屏时 `TabPage` 为各窗格启用细边框，当前焦点窗格通过略亮的顶部会话栏和更亮的会话文字标示；
    窗格顶部状态栏左侧显示六点拖动手柄（悬停时显示四向移动箭头）。拖动时 `TabPage` 覆盖一层落点提示，
    四个方向的落点分别占对应边长的 2/5（中间 1/5 为中性区域），把落点解析为“目标窗格的上/下/左/右”，
    再在 splitter 树中移除并插入该窗格；`TerminalView::setLayoutFrozen()` 会在重排期间冻结终端网格，
    避免临时几何尺寸改写回滚内容。重排完成后布局会随 `stateChanged` 自动保存。
    SSH 窗格的控制条还提供 SFTP 入口；`SftpPanel` 作为可调整宽度的右侧栏放入窗格的 `QSplitter`，
    与 `TerminalView` 并排，再次点击状态栏 SFTP 按钮会关闭侧栏，点击终端不会关闭侧栏。打开侧栏不会夺走终端焦点，
    关闭侧栏后焦点回到终端。
  - `ZDialog` 是所有现代对话框的基类：Linux 使用无边框自定义标题栏；macOS 使用原生标题栏并隐藏自定义标题栏。
    静态表单由 `.ui` 文件生成。
    `ZDialog::confirm/information/warning/about` 统一提供确认、提示和关于对话框，
    替换系统 `QMessageBox`，确保标题栏关闭按钮和底部按钮样式与应用一致；消息正文会显式按内容宽度计算
    换行后的高度，避免长错误信息在底部被裁切。
  - `ShortcutModel` 定义可配置动作清单（id、名称、说明、平台默认值）与生效规则：用户在配置中保存的组合
    优先，缺失或无法解析时回退到默认值。`MainWindow` 依据清单重建 `QShortcut`，同时刷新标题栏、窗格
    按钮提示和 macOS 原生菜单；`TerminalView` 在终端获得焦点时直接匹配复制/粘贴组合，
    因此终端按键不必等到窗口级快捷键分发。
  - `ProfileSelectorDialog` 是 Tabby 风格的搜索选择器：300ms 滑入与遮罩渐显、搜索框、最近连接、分组标题、主机地址和键盘选择；
    `SftpPanel` 是 SSH 窗格右侧的 SFTP 浏览器（面包屑、列表、上传/下载、新建目录、新建文件、删除、筛选和进度条）；
    窄侧栏会按宽度自动隐藏修改时间/权限列；远程编辑会话由 `SftpEditManager` 管理并独立于面板浏览操作。
  - `TunnelDialogs` 提供 `TunnelEditorDialog` 与 `TunnelManagerDialog`：前者编辑隧道类型、绑定主机、
    监听地址/端口、目标主机/端口和“启动应用时自动启动”，后者以无模态窗口显示隧道卡片、运行/失败状态
    及启动/停止/编辑/删除入口。运行状态由 `SshTunnelManager` 的信号刷新；修改立即写入主窗口配置，
    主题变化或主窗口应用新配置后刷新列表。
  - `Theme` 提供主题定义、全局 QSS 和字体辅助；`IconPainter` 对 Tabby 自带的 SVG 图标使用预渲染位图着色，
    常用操作由 QPainter 绘制，文件和链接使用嵌入的 Line Awesome 字体。

## 终端渲染与输入

`TerminalView` 不直接解析字节流，而是把所有 PTY/SSH 数据交给 `TerminalEmulator`。模拟器维护屏幕、
回滚历史、光标、模式、选择/鼠标状态以及 UTF-8 增量解码；`TerminalView` 只负责网格度量、绘制与输入编码。
模拟器同时累计回滚裁剪与内容重置计数，视图据此把选区、滚动锚点绑定到原内容；行被淘汰时平移或清空选区，
备用屏切换、完整重置与列宽变化时清空选区。
粘贴内容超过 4 MiB 时在编码前拒绝并发出 `inputRejected()`；其余输入进入 `TerminalView` 的 8 MiB 有界队列，
只按后端容量反馈逐块发送：本地 PTY 使用写缓冲容量与变化信号，内置 SSH 通过 worker 报告队列大小和已接收字节。
后端暂时已满时数据留在界面队列中等待，不丢弃；队列本身达到上限时拒绝新增输入并提示，不再静默清空或丢弃已接受输入。
终端查询产生的回复额外保留 1 MiB 余量，避免被用户输入队列挤掉。

- 每个窗格持有一个模拟器，重连时重置模拟器并保留窗格外观设置。
- 本地会话通过 `PtyProcess`，内置 SSH 通过 `BuiltinSshBackend`，OpenSSH 通过系统进程启动 ssh。
- 未配置 Shell 时按 `$SHELL`、当前用户登录 Shell（`getpwuid`）、`/bin/bash`、`/bin/sh` 的顺序解析。
- 输出通过事件队列汇入 `TerminalEmulator::feed()`；键盘输入由 xterm 风格编码后写入对应通道。
- macOS 上 Qt 把物理 Command 映射为 `Qt::ControlModifier`、物理 Control 映射为 `Qt::MetaModifier`。终端输入层
  将物理 Control 编码为终端 Ctrl、物理 Option 编码为 Meta/ESC；物理 Command 不透传到终端，应用快捷键使用
  Command。标签切换在 macOS 上使用物理 Control+Tab（以及 ⇧⌘[/]），避开系统保留的 ⌘Tab。
- 绘制时按行/单元格绘制，支持同属性文本 run、宽字符、下划线/粗体/斜体、反显、256/真彩色；
  光标形状可由 DECSCUSR 覆盖用户设置。
- Qt 5 下终端字体使用整数像素度量（`ForceIntegerMetrics`），Qt 6 下使用原生字形度量；
  CJK 回退字形若高于标称字号，则自动选择较小的回退像素字号，宽字符仍按双格居中绘制。
- `TerminalLink` 按逻辑行识别终端中的 http/https/ftp URL 以及 `www.` 开头的网址，合并软换行并忽略尾部空白和句末标点；
  鼠标悬停时在下划线范围上绘制提示并显示手型指针，单击发射 `urlActivated`，由 `Pane` 通过
  `QDesktopServices::openUrl()` 打开；右键菜单也提供“打开链接”。

## 会话启动与分屏

`SessionLauncher::create()` 返回 `LaunchSpec`：

- 本地：解析 shell、工作目录与环境变量，后端为 `Process`；
- OpenSSH：找到系统 ssh，解析跳板机链，生成临时 ssh config，`keepAliveFiles` 保持临时文件生存期；
- 内置 SSH：生成 `BuiltinSshPlan`，包含跳板链、目标主机、known_hosts 路径、超时与保活设置。

`SessionRequest` 可携带可选的 `remoteDirectory`。设置后，`SessionLauncher` 会忽略主机配置里的
`remoteCommand`，生成 `spec.initialInput = "cd '<quoted path>'"`，并在 `LaunchSpec` 中保留该请求；
`TerminalView` 在 SSH 会话首次可用（`sessionEstablished`）时把初始输入转换为终端回车写入，
因此 OpenSSH 与内置 SSH 后端都进入交互式 shell 并切换到指定目录。该字段随会话布局保存，
重连、复制标签和会话恢复会重新应用；本地请求会忽略该字段。

`MainWindow` 创建窗格后先把它加入 `TabPage`/标签界面，再调用 `startSession()`，使状态、标题和错误
能通过既有信号链刷新到标签和窗格状态。分屏时使用同一 `SessionRequest` 新建窗格，再插入 `TabPage`
的 splitter 树。

主窗口的页面栈以 `HomePage` 为第 0 页，标签页随后加入；`MainWindow` 通过当前页面控件而非栈索引切换。
没有标签时（启动、关闭最后一个标签、恢复后没有可用标签）显示 `HomePage`，标签栏为空并自动收缩。

`TabPage::layoutState()` 递归序列化分屏树（方向、相对尺寸、叶子请求），标签页自定义标题随
`SessionTabState` 保存并在恢复时写回 `TabPage`。配置保存时会裁剪已不存在的
SSH 主机引用，并限制深度、窗格数量和标签数量。分屏后也可以在当前标签页内拖动窗格顶部状态栏左侧的六点手柄，
把窗格移到其他窗格的上/下/左/右边缘；`TabPage` 会更新 splitter 树并重新聚焦被拖动的窗格。
活动窗格可在标签页内最大化：`TabPage` 隐藏祖先 splitter 中除目标分支外的其他分支，并冻结其他
`TerminalView` 的布局；还原时重新显示分支、恢复原分屏尺寸并解除冻结。最大化不改变分屏树，
`layoutState()` 使用保存的原始尺寸；关闭、分割、移动或切换活动窗格前会先还原最大化状态。

## 配置与连接选择器

顶栏连接图标不再弹出传统 `QMenu`，而是打开 `ProfileSelectorDialog`。它覆盖在主窗口上，
使用窗口内容区快照作为暗化背景；打开时面板从上方 50px 处滑入（300ms ease-out），遮罩同步淡入。
顶部为搜索输入，下面先显示“最近连接”分组（最多 3 个，末尾提供“清除最近连接”），再按主机分组列出
全部 SSH 主机（图标、名称、地址与内置/跳板标记），底部提供快速连接、SSH 隧道、新建和管理入口。
选择器支持输入过滤、上下键/PageUp/PageDown/Enter、Esc 和点击空白关闭；点击主机行会立即返回并打开对应标签。
选择器不修改会话状态，只负责返回选择结果。

最近连接的 ID 按使用顺序保存在 `config.json` 的 `recentProfiles` 字段，最多 3 个；打开 SSH 主机成功后
由 `ConfigStore::rememberRecentProfile()` 移到队首，配置裁剪时丢弃已删除主机的引用。选择“清除最近连接”会清空该列表并关闭选择器。

快速连接由 `QuickConnectDialog` 收集 `ssh ...` 命令或 `ssh://` 地址，`SshQuickConnect` 解析出主机、用户、
端口、私钥、需要保留的交互选项以及目标后的可选远端命令；目标后的参数会合并为远端命令字符串并由系统 ssh 传递。
快速连接只影响当前进程；带一次性远端命令的会话退出时不会触发自动重连。

设置页“SSH 主机”页的“从 SSH 配置导入…”按钮调用 `discoverSshConfigAliases()`；它按 OpenSSH 规则读取
`~/.ssh/config` 及其 Include（相对路径基于 `~/.ssh`，支持通配符），过滤通配符/否定模式和已存在的主机，
再由 `SshConfigImportDialog` 让用户勾选导入。导入的主机以别名作为 `host`，属于“SSH 配置”分组，
连接时仍由系统 ssh 解析 HostName、User、Port、IdentityFile 和 ProxyJump。主机编辑器的“解析”按钮
调用 `SshConfigResolver` 展示 `ssh -G` 结果，便于在界面中确认别名实际指向。

## SSH 隧道

“SSH 隧道”选择器入口打开 `TunnelManagerDialog`。隧道定义包含绑定的 SSH 主机（OpenSSH 或内置 SSH）、
类型（`local`/`remote`/`dynamic`）、监听地址/端口、目标主机/端口、动态转发的 SOCKS5 用户名和 `autoStart`；配置保存在
`config.json` 的 `tunnels` 字段，规范化时会丢弃缺少主机或无效端口/目标类型的条目，并为缺失 ID/名称补齐值。

`SshTunnelManager` 按主机后端选择传输。OpenSSH 主机启动
`ssh -N -o ExitOnForwardFailure=yes -o BatchMode=yes` 进程；若主窗口能找到与当前主机及跳板链连接字段匹配、
状态为运行中且 ControlPath 存在的终端，则通过 `ControlMaster=no` 复用该已认证连接，否则独立连接。
内置 SSH 主机由 `BuiltinSshBackend::startTunnel()` 在 worker 线程中建立 libssh2 连接链（密码、私钥口令、
主机密钥和 OTP 提示沿用主窗口的提示/保险库流程），再建立本地/远端监听并复用最终的 libssh2 会话转发多个
客户端连接；SOCKS5 动态转发支持无认证握手或用户名/密码子协商（RFC 1929）及 CONNECT（IPv4、IPv6、域名）。
用户名保存在配置中，密码不写入配置：worker 通过 `SshPromptRequest::SocksPassword` 向主窗口请求密码，
主窗口优先从保险库读取（键为 `tunnel:<id>:socks-password`），否则弹出提示并允许保存到保险库；OpenSSH 的
`-D` 不提供本地 SOCKS5 认证，因此用户名/密码认证仅支持内置 SSH 动态隧道。隧道列表会显示启动中、运行中、
已停止或失败状态，端口占用、远端拒绝转发和认证失败会显示在状态列中。

管理窗口为无模态窗口，关闭后隧道继续运行；`MainWindow` 在启动完成后会尝试启动 `autoStart` 隧道。
OpenSSH 隧道进程因认证失败退出时，`SshTunnelManager` 会标记该失败是否需要交互认证；`MainWindow` 若发现
同主机没有正在启动或运行的终端，会自动打开该主机终端，并在其 `sessionEstablished` 信号到来后重试失败的
隧道。已有启动中或运行中的同主机终端时只等待或不再自动打开，避免重复标签；一次自动打开后若重试仍失败，
不会继续循环打开，需要用户重新启动隧道时再进入新的尝试。自动启动的隧道同样适用。内置 SSH 隧道在启动时
按需进入认证提示。窗口关闭时由 `MainWindow` 停止本程序启动的全部隧道，并清理待重试状态。

## SFTP

SSH 窗格顶部状态栏中的 SFTP 入口通过 `Pane::openSftpPanel()` 创建 `SftpPanel`，作为右侧栏加入窗格内的
横向 `QSplitter`，与终端并排显示并可拖动调整宽度；打开侧栏不关闭终端、不抢走终端焦点，点击终端也不会关闭
侧栏。再次触发状态栏 SFTP 按钮时，`Pane` 调用 `closeSftpPanel()` 关闭并销毁侧栏。
`MainWindow` 从当前 `TerminalView` 的 `LaunchSpec` 快照通过 `sftpLaunchSpecForSession()` 构造
`SftpLaunchSpec`，不重新读取已编辑的配置：OpenSSH 主机使用系统 `sftp`，内置 SSH 主机复用启动时的
`BuiltinSshPlan`；重连调用 `Pane::startSession()` 时会先关闭旧 SFTP 侧栏。`TerminalEmulator` 解析
OSC 7 与 OSC 1337;CurrentDir，`MainWindow` 把 `Pane::currentDirectory()` 传入 `SftpLaunchSpec.initialDirectory`；
`Pane::currentDirectory()` 优先使用终端上报的目录，尚未上报时回退到 `SessionRequest.remoteDirectory`，
因此恢复会话即使没有 shell integration，重新打开 SFTP 也会定位到会话记录的远端目录；
`SftpPanel` 在 ready 后用该目录作为初始列表路径，并处理 `~` 展开；首次读取失败时回退到 SFTP 主目录。
终端窗格和 SFTP 侧栏都接受本地文件或目录拖拽：终端窗格按当前目录（优先 OSC 7/1337，未上报时回退到会话远端目录）
打开或复用 SFTP 侧栏并排队上传，
SFTP 侧栏直接上传到当前显示目录；多个本地文件或目录按队列串行处理，目录递归上传并跳过符号链接和特殊文件，
顶层同名条目会被拒绝或按既有文件覆盖流程确认。拖拽优先接受复制动作；旧版 Peony 的拖拽载荷只提供
`Qt::MoveAction`（包含 `peony-qt/encoded-uris`），按兼容例外接受并仍以复制语义上传，其他只提供移动动作的源端拒绝。
上传批次在连接未就绪时显示等待状态；目标目录不可访问时会取消该批次并报告目标路径，
浏览目录回退到主目录或根目录时不会接管或改投等待中的上传请求。

SFTP 侧栏内部维护复制剪贴板：右键选中的文件/目录或按复制快捷键后，在目标目录按粘贴快捷键或通过右键
“粘贴”启动 `SftpCopyJob`。复制先扫描源目录并下载文件到 `QTemporaryDir`，再按父目录优先顺序创建目标目录，
最后上传文件；同目录复制或目标重名时由 `SftpCopyJob::availableCopyName()` 生成带“ (副本)”后缀且保留文件扩展名
的唯一名称，不覆盖现有条目。目录创建或上传失败时，任务只回滚本次新建的文件和目录；清理失败会在错误信息中提示。
符号链接和特殊文件会跳过，目录复制到自身或子目录会被拒绝；取消或关闭侧栏/连接中断会中止任务并回滚已创建目标。

传输取消由 `SftpClient::cancelTransfers()` 提供，取消范围仅限上传和下载请求，不关闭 SFTP 会话，也不影响目录读取、
重命名等非传输操作。系统后端为每个传输请求分配编号，移除尚未开始的请求、终止当前 `sftp` 进程，并分别通过
`transferFinished(false, ..., "传输已取消")` 结束每个调用；排队中的上传阶段会清理本地暂存，已进入提交阶段的
上传会清理远端临时文件。内置后端在共享会话中记录取消阈值：当前 worker 的上传/下载循环检查阈值后退出，
尚未执行的请求在开始前直接返回取消结果；之后的新请求使用更大的编号，不会被先前取消影响。
`SftpPanel` 在传输期间显示队列剩余数量和“取消”按钮；取消后仍统计每个已排队请求的结束回调，直到队列排空再恢复界面，
普通上传/下载批次中已成功提交的文件保留。复制任务的目录创建改为逐项请求，取消时停止后续目录和文件并进入回滚流程。

远程文件编辑由 `SftpEditManager` 通过独立 `SftpClient` 连接执行，因而编辑器保存上传不会占用浏览队列。
右键单个普通文件选择“编辑”后，文件下载到权限受限的 `QTemporaryDir` 并交给系统默认应用；管理器同时监听
临时文件与其所在目录，保存后经过短防抖，先上传本地一致快照。上传前重新列出远端父目录并比较大小和修改时间：
远端仍是同一普通文件时直接上传；发生变化或基线不可信时询问是否覆盖，文件消失时询问是否重新创建；上传成功后
再次列出父目录更新基线，便于后续保存复用同一会话。上传失败或连接断开时保留本地编辑会话，下一次保存会重新建立
编辑连接；关闭会话会清理临时文件和监听。关闭 SFTP 侧栏、重连以及关闭窗格/标签/窗口前会检查尚未上传完成的本地修改并提示，
已同步且未再修改的编辑会话不会阻止关闭。
该连接沿用同一个 `SftpLaunchSpec`：OpenSSH 复用 ControlPath，内置 SSH 会建立新的后端连接，
因此内置主机首次进入编辑时可能再次经过认证提示。

- **OpenSSH 主机**：`SessionLauncher` 为每个终端会话生成唯一的 `ControlPath`
  （`SshCommandBuilder::sharedControlPath()` 带会话令牌），使终端成为该会话的 OpenSSH 连接共享 master；
  控制路径同时保存在 `LaunchSpec`/`SftpLaunchSpec` 快照中，因此同时打开多个窗口或多个窗格不会争用同一 socket。
  `SystemSftpClient` 使用系统 `sftp -b -` 执行 `pwd`、`ls -la`、`put/get`、
  `mkdir`、`rm`、`rmdir`、`rename`，并通过 `ControlMaster=no` 加同一 `ControlPath` 复用终端的认证和现代 SSH 算法；
  没有 master 时退回直连并依赖密钥/Agent，批处理模式不会弹出密码提示。
  Windows 侧栏初次登录被拒绝时，后台用 `ssh -G` 检查直连目标、主机密钥文件和允许的认证方式。
  仅在目标一致且服务器明确支持交互认证时切换到内置 SFTP，复用现有主机密钥校验及凭据对话框。
  目录列表由 `ls -la` 输出解析而来，默认包含隐藏文件/目录；
  列表输出解析在后台线程执行，解析完成后回到界面线程交付结果；
  `SftpPanel` 浏览时传 `resolveSymlinks=false`，不再为每个符号链接执行目标探测；用户双击链接时通过
  `SftpClient::resolveSymlink()` 只解析该路径（系统后端单次 `ls -la`，内置后端使用跟随目标的 `stat`），
  再根据结果进入目录或按文件下载。`listDirectory(..., true)` 仍保留给需要批量解析的调用方。
  文件传输采用一个命令一个进程、队列串行执行；上传先写入同目录 `.zerminal-part-*` 临时名。每次上传都会先验证
  源文件是普通文件：上传在后台线程直接打开源文件（`O_NONBLOCK`、`O_NOFOLLOW`）并对实际文件描述符执行 `fstat`，
  只读取通过校验的普通文件描述符，再生成 0600 的暂存副本并用 `put -p` 上传，避免源文件在排队期间变化或阻塞，
  也避免共享目录中的远端临时文件在传输期间暴露内容。
  提交到新文件时只恢复普通 rwx 权限位（不复制源文件的 setuid/setgid/sticky）；覆盖已有文件时保留目标权限。
  提交前用 `ls -la` 重新检查目标（包括隐藏文件）：未获覆盖授权或目标不是普通文件时拒绝；获授权时用 `chmod` 保留旧文件
  权限，再 `rename` 为最终路径。未授权的成功提交使用服务端硬链接（`ln` 后删除临时名）保证不覆盖已有目标；
  服务器不支持时保留原路径并报错。下载先写入本地同目录临时文件，完成后按覆盖授权用原子替换提交；
  本地覆盖提交使用不跟随链接的检查，符号链接、FIFO、目录等检查时已存在的非普通目标一律保留并报错；
  检查时目标不存在时走硬链接不覆盖提交。检查与 `rename` 不是原子组合，不对并发替换作绝对保证。
  重命名会先用 `ls -la` 检查目标父目录，目标名称已存在时拒绝并保留原条目，再执行 `rename`；
  检查与重命名同样不是原子组合，不对并发创建的目标作绝对保证。
  取消下载时会先摘下当前任务、断开正常完成路径并确认进程退出，再由一次性回收回调删除本地暂存文件，
  迟到的成功结果不会触发提交。任务收尾期间新增请求只进入队列，当前任务提交或清理完成后再启动下一项；
  正常完成或取消都会一次性取走并清空下载暂存路径和发送标记，避免之后关闭面板误删已复用的路径。
  取消或关闭连接时会先终止当前任务并收集当前及队列中的暂存路径，再交给后台 `sftp` 清理进程处理，不阻塞 GUI；
  终端 ssh 通过 `ControlPersist=15` 短暂保留已认证的 master，后台清理进程即使遇到终端替换仍能复用旧连接。
  本地暂存使用 `O_EXCL` 创建，后台复制在失败或取消时由 worker 单方面删除暂存文件；只有完整复制成功后才以
  `HandedOff` 状态把清理责任交给 GUI，避免同一路径被删除两次或误删已经复用的文件。退出应用时，主窗口在
  事件循环仍存活时关闭 SFTP 侧栏。关窗阶段的主动 SFTP 等待（逐窗格停止传输/轮询进程和最后的远端清理）
  与主入口兜底共用同一个 2 秒预算；该预算不约束事件循环结束后 Qt 对仍运行的 `QProcess` 的析构等待，
  因此不承诺整个应用进程在 2 秒内退出。只有用户确认关闭后，关窗和主入口兜底才拒绝新的 SSH 认证提示，
  取消关窗不会中断仍在进行的会话认证。
- **内置 SSH 主机**：`Libssh2SftpClient` 包装 `BuiltinSshBackend::startSftp()`。连接链、认证、主机密钥验证和
  保险库/密码提示全部复用内置终端机制；目录读取、上传、下载、新建目录、重命名和删除操作在 worker 线程中以阻塞
  libssh2 调用执行，结果通过信号返回 GUI。上传源文件同样通过 POSIX 打开的实际文件描述符进行 `fstat` 校验。
  上传通过临时远端文件提交：覆盖前重新检查目标，未获授权、目标不是普通文件、
  无法确认类型或无法保留旧权限时拒绝；仅在服务器支持原子替换时直接替换，失败时保留原路径，不再用两次重命名模拟。
  下载使用同目录临时文件分段写入，成功后通过 `commitLocalTransferFile` 按授权提交并原子替换目标。重命名前用 `LSTAT` 检查目标路径，
  目标已存在或检查失败时保留原条目。

两种客户端都实现 `SftpClient` 的异步接口；`SftpPanel` 只依赖该接口，负责面包屑路径、列表筛选、文件图标、
元数据列、文件和目录上传/下载、新建/重命名/删除/修改权限操作、进度条和错误提示；新建目录、新建文件和重命名都在列表项内直接编辑，
不弹出输入对话框（重命名可通过菜单或 F2 启动）；新建文件通过空临时文件经上传流程创建 0 字节目标，重名时复用内联重名校验并拒绝；
路径栏通过双击当前路径或空白处、或按 `Ctrl+L` 切换为
行内输入，支持绝对路径、相对路径、`~` 和 `..` 规范化，点击其他位置或按 `Esc` 取消编辑，
路径栏左侧的后退/前进按钮、`Alt+←`/`Alt+→` 与鼠标侧键按访问历史切换目录；右键“移动到…”复用重命名接口完成跨目录移动；
路径栏右侧的终端按钮和列表右键菜单“在当前终端切换目录”会发出
`SftpPanel::switchTerminalDirectoryRequested(remoteDirectory)`；当前终端处于已连接且非备用屏
状态时，`Pane` 直接向现有终端写入转义后的 `cd '<dir>'` 并聚焦终端，不新建标签页、不重连终端或 SFTP。
若当前终端未就绪、正在启动或处于全屏备用屏程序中，则自动回退发出 `openRemoteTerminalRequested`。
列表右键菜单同时提供“在新标签页终端中打开当前目录”（发出 `SftpPanel::openTerminalRequested`），
`MainWindow` 以当前 `SessionRequest` 的 profile 新建干净标签页并写入 `remoteDirectory`，
不关闭原 SFTP 侧栏，也不在新标签页自动重复打开第二个 SFTP 侧栏；
目录路径仍随会话布局保存，手动点击新标签页 SFTP 按钮、重连、复制标签和恢复时会继续定位到该目录。
路径栏右侧的书签按钮打开常用目录菜单：列出书签并可直接跳转，底部按当前目录状态显示添加或移除书签；
书签由 `SftpPanel::settingsChanged` 写回 `MainWindow`，所有侧栏同步，并按 `SftpSettings::bookmarks`
保存到 `config.json` 的 `sftp.bookmarks`；设置页“SFTP”列出书签并支持批量移除。
列表右键菜单的“排序”按名称、大小或修改时间切换升序/降序，默认“目录优先”，取消后目录和文件按当前字段混合排序；
当前目录和搜索命中复用同一比较规则；
列表支持 `F5` 刷新、`Delete` 删除所选、`Ctrl+A` 选择当前可见项和 `F2` 重命名；同目录刷新在重新填充列表时按远端路径
恢复选择与滚动位置，过滤文本和当前排序保持有效。
普通目录列表在后台线程完成过滤和排序，界面线程只创建前 500 个条目；页脚“加载更多”按相同大小继续渲染下一页。
筛选输入经过 120ms 防抖；排序、筛选、搜索和导航通过递增的代次号丢弃旧后台任务，避免过期结果覆盖当前视图。
排序或筛选刷新期间列表暂时禁用，筛选输入仍可继续编辑；后台刷新期间用户输入会令旧任务失效并重新计算。
上传、新建、重命名和粘贴的同名检查使用完整 `currentEntries_` 共享快照，避免未加载项被忽略；
刷新以及排序/筛选重建后的选择和滚动恢复限定在当前已渲染分页内。
排序字段、升序/降序、目录优先、高级搜索预算和常用目录书签保存在 `config.json` 的 `sftp` 对象中；侧栏内切换排序通过
`SftpPanel::settingsChanged` 经 `Pane` 写回 `MainWindow`，并同步到其他已打开的 SFTP 侧栏；设置页“SFTP”可直接修改这些偏好；
右键“复制路径”把选中项的远端完整路径写入系统剪贴板，多选时每行一个；空白处或“上一级”行可复制当前目录路径。
“修改权限…”使用 `SftpClient::chmodPath()`：系统后端发送 `chmod` 批命令，内置后端用
`LIBSSH2_SFTP_SETSTAT` 设置权限位；单选和多选共享一个权限对话框，多选时批量提交非符号链接条目并跳过符号链接，
不修改链接目标。部分条目失败时在完成后汇总成功数、失败路径和跳过数，并刷新当前目录。
目录下载先通过 `listDirectory()` 递归扫描远端目录，跳过符号链接和特殊文件，再创建本地目录并复用
文件下载队列；本地目标目录必须尚不存在，跳过的条目数量会显示在最终状态中；
目录上传先递归枚举本地目录，跳过符号链接和特殊文件，拒绝远端同名顶层条目，再逐个创建远端目录并复用
文件上传队列；
删除按条目类型选择 `unlink`/`rmdir`，目录链接只删除链接本身；包含真实目录时先递归列出目录内容，
非空目录只在用户确认后按由深到浅的顺序递归删除，多选删除逐个提交并汇总失败项。
窄侧栏会自动隐藏修改时间/权限列。系统 `sftp` 在批处理模式下不输出进度：上传时
`SystemSftpClient` 用额外的 `sftp ls -l` 轮询远端目标文件大小，下载时轮询本地目标文件大小，再以
`transferProgress` 信号更新百分比和已传字节；`Libssh2SftpClient` 直接使用 libssh2 的字节计数进度。
覆盖授权由 `SftpPanel` 传入提交层，默认不覆盖：上传前检查当前目录中已显示的同名远端文件/目录，下载前检查
目标冲突；单文件下载会在对话框中明确询问是否覆盖，最终提交仍会再次确认目标状态。批量下载按目标文件系统
（通过探测判定）的大小写规则判断批内重名，并拒绝批内同名、目标同名目录和未确认的已有文件。本地提交在
未授权时使用 Unix 硬链接完成原子不覆盖提交；硬链接不可用时直接失败，不回退到可能覆盖目标的 rename。
上传/下载失败时会在同一 SFTP 会话内自动重试，最多重试 2 次，并在重试前发出 `transferRetrying` 让侧栏显示重试进度。
重试保留暂存文件：系统后端使用 `put -p -a` / `get -a` 从服务端或本地已传偏移继续，内置后端在上传时按远端临时文件大小定位源文件、
下载时按本地临时文件大小定位远端句柄，写入前用 `lseek` / `libssh2_sftp_seek64` 对齐偏移。重试耗尽后若错误仍是瞬态连接失败，
且自动重连开启，客户端保留排队任务和暂存文件并进入重连；取消、关闭会话或最终放弃重连时才清理本地暂存。
断点续传假定同一路径的源文件在重试或重连之间未发生变化；系统上传使用本地暂存副本隔离源文件变化。
上传失败、取消或最终放弃重连时会停止在途连接，不删除原目标。最终放弃重连时记录未能清理的远端上传暂存路径：
系统后端在下一次 `pwd` 成功后重试独立 sftp 清理进程，内置后端在下一次连接成功后通过后台静默 `unlink` 清理。
`SftpPanel` 在客户端队列之上维护逐文件传输队列：一个批次只有当前文件提交给 `SftpClient`，其余等待项保留在面板；
每次 `transferFinished` 后记录成功/失败/取消状态并提交下一项，因此暂停、上下移动、移除等待项和失败重试不会与客户端内部的恢复队列冲突。
“队列”对话框展示当前、等待、成功、失败和已取消状态及数量汇总；底栏“暂停/继续”控制后续提交，当前正在传输的文件继续完成。
自动重连期间当前文件仍由客户端恢复，连接恢复后若队列未暂停就继续提交下一项；最终 `connectionClosed` 才清空面板传输状态。
该队列覆盖侧栏发起的文件上传/下载批次；目录复制仍由 `SftpCopyJob` 自己的传输队列管理。
默认筛选仍只按文件名做不区分大小写的子串匹配；高级搜索通过同一个 `listDirectory(path, false)` 接口逐目录异步遍历，
不探测符号链接目标，支持正则表达式、通配符和递归子文件夹；`*.py` 这类无法作为正则解析但包含通配符的表达式会按通配符模式匹配。
普通浏览、搜索、复制/删除/下载扫描和远程编辑基线检查都传 `resolveSymlinks=false`；符号链接在列表中保持链接类型，
双击时由 `SftpPanel` 单独解析目标类型，目录链接进入目录，文件链接进入下载流程。搜索结果中的符号链接不作为目录递归。
结果保留相对路径与完整远端路径，双击目录可直接进入，返回目录或刷新时结束搜索。搜索按
`SftpSearchLimits` 限制已扫描目录、已检查条目和命中结果数量（默认 2000 / 100000 / 2000），达到任一上限即停止，
在摘要和状态栏标记结果可能不完整。
搜索结果排序后同样按 500 项分页写入 `QTreeWidget`，通过底部“加载更多”追加当前排序下的后续命中；
排序会丢弃当前已渲染页并重新渲染首页，搜索摘要仍显示完整命中总数。列表和搜索都复用分页渲染路径，
批量插入期间临时关闭视图刷新。
当前保留 `QTreeWidget` + 500 项分页 + 后台排序/筛选的方案：在现有搜索上限（2000 条结果）下，已渲染对象数量受控，
同时保留内联重命名、右键菜单、选择和现有 UI 行为。后续如要支持万级以上同时可见条目，再迁移到自定义
`QAbstractItemModel` 与虚拟视图，并同步重做这些交互和 UI 测试。

## 会话恢复

启动时 `MainWindow::performStartup()` 按以下优先级选择：

1. `--profile` 指定的 SSH 主机；
2. 配置允许且启用了 `restoreOnStartup` 时，恢复 `savedSession`；
3. 显示 `HomePage` 主界面（不再自动创建本地终端）。

恢复流程：

1. 从保存的每个标签收集叶子请求；
2. 为每个请求调用 `SessionLauncher::create()`；本地启动失败、SSH 主机配置缺失等情况会显示错误占位，
   而不会阻止其他标签恢复；
3. `TabPage` 按保存的方向/尺寸重建分屏树；
4. 本地终端和 OpenSSH 会话直接启动。SSH 会话在 `autoReconnectSsh` 关闭时显示“重新连接”占位；
5. 内置 SSH 会话放入启动队列，在界面显示后逐个启动。这样多个内置 SSH 会话不会同时弹出多个
   主密码/主机密钥对话框，并且前一个会话完成交互后再启动下一个。

## 断线自动重连

`MainWindow` 只对已建立过的 SSH 会话启动运行中断线重连：`TerminalView` 在 OpenSSH 控制套接字就绪、
内置 SSH 连接完成或首次收到远端数据后标记会话已建立，并在 SSH 后端异常/非零退出，或连接尚未建立就结束
时发出 `sessionEndedUnexpectedly(wasEstablished)`。因此本地终端退出、远端正常退出（`exit 0`）以及首次连接
尚未建立就失败（例如认证失败）都不会自动重连。

重试状态按 Pane 保存。收到意外退出后，若尚未超过 `reconnectAttempts`，则以
`reconnectInterval * 2^(attempt-1)`（上限 60 秒）安排下一次尝试；重试尝试自身在建立前失败时继续使用
同一重试序列，成功建立连接后清理计时和次数。等待期间在窗格状态栏/恢复横幅显示“自动重连中（第 N/M 次）”，
开始实际重连时切回正常的连接进度文本；次数耗尽后保留窗格并显示“自动重连失败，已停止重试”。手动重连、
关闭窗格、关闭窗口、在设置中关闭运行中断线自动重连都会取消待处理的重连；重连前若 SFTP 端点已变化则关闭旧 SFTP 侧栏，
端点未变化时保留侧栏并在新会话建立后更新其连接快照；
会话请求仍由 `SessionLauncher::create()` 从当前配置解析，标签和分屏树保持不变。

## SFTP 断线自动重连与续传

`SftpLaunchSpec` 携带自动重连开关、最大次数和基础间隔；`MainWindow` 从当前会话的重连设置填入这些字段，侧栏按该策略工作。
`SftpClient` 在瞬态连接失败时保留工作：系统后端保留 `Job` 队列和暂存路径，重连时在队首插入 `pwd` 探针；
内置后端在客户端层串行化目录列表和上传/下载请求，失败的文件传输携带原临时路径与 `resume` 标记，重连后重新投递。
认证失败、主机密钥变化、权限或配置错误等硬失败不触发自动重试。重连过程通过 `connectionLost`、
`reconnectScheduled`、`connectionRecovered` 通知界面；`SftpPanel` 保留当前目录、筛选、排序、选择和滚动状态，
重连期间禁用操作，恢复后继续排队任务；只有最终 `connectionClosed` 才清理面板状态。
自动重试耗尽后，侧栏底部显示“重新连接”按钮；手动重连成功后重新读取当前目录。
传输失败时 `SftpPanel` 按请求保存失败项，底部“失败项”菜单支持单项重试和全部重试。
目录上传的 `mkdir` 阶段也会重连：系统后端把瞬态失败的 `Mkdir` 转为 `MkdirCheck`，重连后先列出父目录，
目标已是目录则视为成功，否则再投递 `Mkdir`；内置客户端把 `mkdir` 请求排队，内置 worker 在 `mkdir` 失败后检查目标类型，
目录已存在时按成功处理，避免重放造成“目录已存在”的假失败。
复制任务使用可恢复的浏览、传输和 `mkdir` 阶段，最终失败对话框会给出回滚结果并提供重试入口；
单次重命名/移动失败后也会在失败对话框中提供重试。
终端重连时 `Pane::startSession()` 比较新旧 SFTP 端点（主机、端口、用户、跳板链、系统/内置后端），
相同则保留侧栏并在 `sessionEstablished` 后更新 `SftpLaunchSpec`，不同才关闭侧栏。
单次重命名/移动本身仍不会自动跨重连重放，失败后依靠对话框重试；自动重连最终放弃后记录的远端上传暂存在下一次连接成功后清理。

## 提示、保险库与线程

`BuiltinSshBackend` 在后台线程运行 libssh2，通过有上限的队列把终端输出交给界面。需要用户输入时，
`SshPromptRequest` 异步送达主线程的 `MainWindow::handleSshPrompt()`。取消会话会唤醒等待输入的工作线程，
由工作线程自行释放连接并退出，不阻塞窗口关闭：

- `Password` / `Passphrase` / `SocksPassword`：若保险库已解锁且存在条目则直接返回；否则显示
  `SecretPromptDialog`。SOCKS5 密码使用 `tunnel:<id>:socks-password` 键。
  若保险库存在但锁定，会先提示解锁；用户也可以跳过并手动输入。
- `KeyboardInteractive`：每个 prompt 单独显示 `SecretPromptDialog`，支持 `echo`、`instruction`、
  `promptIndex`/`promptCount`、空响应和多轮提示；取消会中止本轮并停止后续 prompt。
  该类型不提供“保存到密码保险库”选项，OTP 或一次性响应不会被持久化。
- `HostKeyUnknown`：显示 `HostKeyPromptDialog`，展示指纹与 known_hosts 路径，默认接受并保存。
- 用户勾选保存后，主线程通过 `CredentialVault` 保存密钥；内置 SSH 不会收到明文调度参数。
- 密码学操作（PBKDF2、AES-GCM）在主线程只发生于创建/解锁保险库时；会话建立和传输均在后台线程。

保险库保存内置 SSH 需要的密码/口令和内置 SOCKS5 隧道的密码；OpenSSH 后端的认证完全由系统 ssh 负责。

内置 SSH 的 `auto` 认证会先尝试可用的 ssh-agent 与私钥，然后用 `libssh2_userauth_list()` 查询服务器
声明的认证方式，按需尝试 `password` 和 `keyboard-interactive`；服务器只声明 keyboard-interactive 时
不会先弹出无用的密码提示。显式选择“键盘交互 / OTP”时直接执行该方式。`BuiltinSshBackend` 通过
`libssh2_session_abstract()` 把 worker 指针交给 C 回调，回调把响应写入 libssh2 的响应数组；每轮最多
接受 8 个 prompt、最多 16 轮，单个响应不超过 4096 字节，异常数量会被拒绝并反馈认证失败原因。

## 配置

`AppConfigData` 保存外观、终端、SFTP 偏好、SSH 超时/保活、会话恢复与运行中断线重连开关/重试策略、窗口几何、
主机列表、跳板机列表、SSH 隧道及会话布局。`ConfigStore` 在保存和加载时做以下处理：

- 生成缺失 ID；去除无效主机/跳板机；修剪不存在或被重复引用的跳板机；
- 规范化 SSH 后端（`openssh` / `builtin`）、认证方式（`auto`/`password`/`keyboard-interactive`/`publickey`/`agent`）和主机分组
  （去除首尾空白、合并大小写变体、限制长度，并保留“未分组”作为无分组状态）；
- 限制字号、行高、回滚行数、窗口尺寸与标签/窗格布局规模；
- 规范化 SFTP 排序字段和书签路径（去重、限制最多 32 个），并把高级搜索的目录/条目/结果预算限制在允许范围内；
- 将 `reconnectAttempts` 限制为 1–10、`reconnectInterval` 限制为 1–60 秒；
- 版本 1–2 的旧配置会迁移一次：关闭点击选中区域复制和右键直接粘贴，默认右键弹出菜单（可选择复制或粘贴），
  用户仍可在设置中分别重新开启这两项行为；
- 以 `QSaveFile` 原子写入，配置目录与文件权限限制为所有者可读写。

如果配置文件无法解析，`main()` 会先备份后以默认配置启动，并在界面中提示用户。

## SSH 连接测试

设置页的 SSH 主机与跳板机条目右侧有“测试”按钮；测试进行期间禁用所有测试按钮，完成后使用 `ZDialog`
显示结果。SSH 主机按其配置的后端测试，并可验证完整的跳板链；跳板机按照引用它的主机后端选择测试后端，
因此不会因为强制使用 libssh2 1.8（不支持现代服务器仅提供的 curve25519/ECDH 密钥交换）而误报连接失败。

OpenSSH 的跳板链诊断按跳依次执行独立的 `BatchMode=yes` 探测：先验证第一跳，再通过已通过的跳板验证下一跳，
最后验证完整跳板链上的目标。中间跳不执行远端命令：探测使用与真实目标连接相同的生成配置和跳板别名，
先完成该跳认证，再通过 `ssh -W <下一跳>:<端口>` 打开 direct-tcpip 通道；收到下一跳的 SSH 问候或正常退出即
视为认证和转发成功。这样既支持只允许转发的堡垒机（例如 `MaxSessions 0`），也不会因为探测使用原始主机名
而和实际连接解析出不同的地址、端口或用户名。最终目标探针才执行 `true` 验证终端/命令阶段。
单独测试 OpenSSH 跳板机时不执行远端命令：使用 `ssh -N` 和临时 ControlPath，只等待认证完成后的控制套接字出现，
因此同样不会因为服务端禁止 shell/exec 而误判。

每跳的失败输出会分类为本地配置/密钥（私钥缺失、权限或格式问题）、主机解析、TCP、SSH 握手、主机密钥、
身份认证、跳板转发或终端/命令阶段。失败阶段与“是否可通过终端交互继续”分开判断：未知主机密钥、需要口令/
密码或服务器提供 `password`/`keyboard-interactive` 的认证失败会显示“需要交互认证”；主机密钥变更、算法
不匹配、仅公钥认证被拒等硬失败显示“连接失败”。因为每个中间探测都会重新建立前置跳板链，只要存在前置跳板，
无法精确归因的失败就显示为“到该跳的链路失败”，并在报告详情中保留原始错误。已经通过的跳板保留成功结果，
首个失败之后的跳板和目标标记为“未测试”。内置 SSH 测试通过 `BuiltinSshBackend::connectionProgress()` 报告
真实的逐跳阶段（包括主机密钥和认证），连接测试和终端连接状态使用同一套 `SshConnectionDiagnostic` 数据。

终端连接状态：OpenSSH 终端在本地 `ssh` 进程启动后先保持 `Starting`。终端通过
`SshCommandBuilder::effectiveControlSharing()` 解析实际参数（包括附加参数中的 `-o`/`-M`/`-S` 覆盖）后，
只有确认存在可监控的 ControlMaster 套接字才等待它出现；共享被禁用或无法确认时进入 `Unknown` 状态并显示
“连接状态未知”，不会无限停在连接中。内置 SSH 终端按 worker 上报的跳板/阶段进度更新状态，直到后端发出
`connected()`。连接进度显示在窗格顶部状态栏，不覆盖终端文字，避免遮挡密码、OTP 或主机密钥确认提示；
退出或断线后才显示可操作的恢复横幅。

每条测试在 `SshConnectionTester` 中拥有独立超时，OpenSSH 启动的进程和内置 libssh2 会话在结果返回、
取消或设置窗口关闭时都会停止并释放。OpenSSH 的多跳探测顺序为串行，任何一跳失败后不再启动后续探测。

## 窗口与主题

- Linux 上主窗口使用 `Qt::FramelessWindowHint`；`FramedWindow` 绘制边框并处理 4px 边缘缩放。
- macOS 上主窗口不设置无边框标记，保留系统标题栏与交通灯；`FramedWindow` 退化为无边距内容容器，
  Linux 自定义窗口控制按钮在 macOS 上不创建，`TitleBar` 继续承载标签栏、新建标签、配置与连接和设置。
- `ZDialog` 子类使用系统标题栏；`ProfileSelectorDialog` 仍是专门设计的无边框搜索弹层。
- `TitleBar` 负责标签栏、新建标签、配置与连接、设置和窗口控制；不再显示常驻侧栏或品牌区。
  `TitleBar` 与 `ZTabBar` 高度为 38px，标签从窗口左缘开始；`ZTabBar` 的标签仅显示标题，
  活动标签铺满高度并使用 `terminalBg` 背景与 2px 顶部细线，不绘制圆角或边框；鼠标悬停标签时显示关闭按钮。
  同一标签栏内所有标签使用相同宽度（取各标签标题所需宽度中的最大值，限制在 132–242px）。
  支持拖动标签调整顺序，拖动时标签副本跟随鼠标，其余标签按插入位置实时计算位移并用 180ms 缓动动画让出空位，
  靠近左右边缘时自动滚动标签栏；释放后 `MainWindow::moveTab()` 同步 `tabs_` 顺序、当前标签索引和会话保存状态。
  后台标签收到终端响铃时设置 `TabInfo::attention` 并在标签左侧绘制提示点，切换到该标签时清除。
  连接入口为仅图标按钮，使用 Tabby 的 profiles 位图图标并保留“配置与连接”提示；
  它紧随标签栏和新建按钮之后，随标签数量向右移动，标签占满宽度后固定在标签区右侧。
  右键标签会打开上下文菜单，可重命名标签页、复制标签页、关闭当前标签页、关闭其他标签页或关闭左侧/右侧标签页；
  `Ctrl+Shift+R` 也可直接重命名当前标签页；
  重命名后的标题优先于终端标题，留空可恢复默认标题；
  复制标签页通过 `layoutState()` 重新创建分屏树并重新启动各叶子会话，复制自定义标题并插入原标签之后；
  关闭的标签页在进程内保留最近 5 个，恢复时复用 `openTabFromLayout()` 重建分屏树、自定义标题和活动窗格，并插入当前标签之后；
  批量关闭由 `MainWindow` 处理并复用 `closeTab()`，右侧/左侧没有标签时对应菜单项禁用。
  保存的主机通过 Tabby 风格的“配置与连接”选择器按分组选择。
- 主题在 `Theme.cpp` 中定义为一组颜色与终端调色板。`ThemeManager::setTheme()` 生成全局 QSS
  并发出信号，所有自绘控件在收到信号后更新标题栏/标签栏/终端颜色。
  新配置的默认主题为 `tabby-dark`；主题卡片列表同时提供午夜蓝、Tokyo Night、One Dark、Dracula、Nord 和日光。
- 主题卡片和字体预览是自绘控件；编辑器与设置静态表单用 `.ui` 描述，动态列表（主机、跳板机、
  保险库条目、主题卡片）由代码生成，以便与模型和主题实时联动。

## Qt 版本与跨平台

- Windows 使用 `SocketCompat.h` 封装 Winsock 套接字、错误码和轮询，SSH 跳板与隧道共用该实现。
  `LocalStage.h` 校验本地上传句柄，`SftpTransfer.h` 通过同目录移动或替换提交下载。
  `PrivateFile.cpp` 在写入前设置配置、保险库和暂存文件的访问权限。
  构建与部署见 [Windows 说明](WINDOWS.md)。

- CMake 优先查找 Qt 6，找不到时回退到 Qt 5；`ZERMINAL_QT_MAJOR` 可强制选择主版本。
  Qt 5 的 `find_package` 不指定小版本，已验证 5.12.12 与 5.15.13；Qt 6 已验证 6.12.1。
- Qt 6 把 `QTextCodec` 移出 QtCore、把 `QString::SkipEmptyParts` 改为 `Qt::SkipEmptyParts`、
  `QFontDatabase` 的 `families()`/`isFixedPitch()` 改为静态，并改变了 `enterEvent` 签名；
  这些差异集中在 `QtCompat.h` 和各处的 `QT_VERSION` 条件编译中。
- 键盘/鼠标事件坐标、`QLibraryInfo` 路径和高 DPI 属性也按 Qt 版本或平台做条件处理。
- macOS 的 `.app` 打包、Info.plist 和 `.icns` 由 CMake 的 `MACOSX_BUNDLE` / `MACOSX_PACKAGE_LOCATION`
  以及 `scripts/package-macos.sh` 生成，详见 `docs/MACOS.md`。

## 测试边界

无界面测试覆盖配置、SSH 命令构建、会话启动计划、VT 模拟器、PTY、保险库和 libssh2/SFTP 集成。
系统 SFTP 列表解析使用固定样本独立测试。macOS arm64 的 Qt 6 构建、集成测试与打包验证结果见 [MACOS.md](MACOS.md)。
SFTP 重命名、新建目录、路径输入跳转、移动到目录、多选删除、目录链接删除、非空目录递归删除和递归目录上传/下载使用伪 `sftp`
验证目标存在时拒绝、成功操作、符号链接跳过以及侧栏内联编辑流程；真实 sshd 覆盖两种后端的目录重命名。
`test_sftpedit` 使用伪 `SftpClient` 验证远程编辑的下载、保存上传、基线刷新、冲突覆盖与取消，
`test_sftpsearch` 验证只有普通文件显示“编辑”入口。
`test_sftpsearch` 还覆盖新建文件的内联命名、0 字节创建和重名拒绝。
`test_configstore` 覆盖 SFTP 偏好读写与范围校验，`test_shortcutbindings` 覆盖设置页绑定，
`test_sftpsearch` 覆盖侧栏应用偏好和高级搜索预算。
`test_sftpsearch` 还覆盖多选批量修改权限、跳过符号链接和部分失败汇总。
`test_sftpsearch` 验证普通浏览和搜索都不触发符号链接目标探测、双击时按需解析目录链接；
`test_sftpclient` 与 `test_builtinssh_integration` 验证单路径符号链接解析接口。
`test_sftpsearch` 还验证 1200 项目录的分页与“加载更多”、1200 项搜索结果分页、搜索排序后重置首页、
未加载条目参与筛选、后台排序/筛选后的选择保留，
以及刷新保留选择/滚动/过滤与 `F5` 刷新、`Ctrl+A` 全选和 `Delete` 删除键。
`test_sftpsearch` 验证路径栏终端按钮和列表右键菜单分别发出当前终端切换目录与新标签页打开目录请求；`test_sessionlauncher` 验证初始 `cd`
输入、远端命令清除与非法目录拒绝；`test_splitpane` 验证初始输入在 SSH 会话就绪后发送、当前终端原地 `cd` 不新建标签页也不重开 SFTP、
新标签页继承远程目录但不自动重复打开第二个 SFTP 侧栏，
以及没有 shell 目录上报时手动打开 SFTP 仍定位到会话记录的远端目录；
`test_configstore` 验证 `remoteDirectory` 的保存、恢复和非法值清理。
`test_sftpsearch` 验证书签菜单添加、跳转和移除；`test_configstore` 验证书签路径规范化、去重和数量上限；
`test_shortcutbindings` 验证设置页移除书签。
`test_sftpclient` 验证系统后端取消当前与排队下载、复制任务取消回滚和扫描阶段取消，以及上传/下载失败后保留暂存并
按 `put -p -a` / `get -a` 续传；`test_builtinssh_integration` 使用真实 sshd 验证内置 SFTP 当前下载与上传的取消和
失败重试次数；`test_sftpsearch` 还验证状态栏取消按钮、
上传批次取消和复制任务取消。
`test_sftpclient` 验证系统 SFTP 瞬态列表失败后的自动重连、跨重连上传续传，以及硬失败和关闭自动重连时不重试；
系统端还验证 `mkdir` 已执行但响应丢失后的幂等恢复，以及最终放弃重连后下一次连接清理远端暂存；
`test_builtinssh_integration` 通过终止并重启目标 sshd 验证内置 SFTP 重连、上传和下载在断线后的跨连接续传；
并验证内置后端 `mkdir` 重连和最终失败后的远端暂存清理。
`test_sftpsearch` 验证侧栏断线重建期间保留筛选和选择并在重连后恢复、手动重新连接按钮、失败项菜单单项/全部重试、
目录上传创建目录阶段重连，以及复制和移动失败后的重试入口；传输队列验证逐文件状态、暂停/继续、等待项重排和移除。
`test_splitpane` 验证终端同端点重连时保留 SFTP 侧栏。
拖拽测试覆盖终端与侧栏的文件、目录和混合载荷，包括带尾斜杠的目录 URL，以及旧版 Peony 仅提供 MoveAction 的兼容载荷；
并验证等待连接状态、目标目录不可用时上传批次失败且不会回退改投到主目录或根目录。
终端查找测试覆盖回滚历史与屏幕匹配、大小写、软换行、正则及错误、宽字符列映射、尾部空白和隐藏字符屏蔽；UI 测试覆盖
查找栏信号、窗格触发和真实终端输出中的查找/导航。
终端链接识别测试覆盖 `www.` 网址、软换行、括号路径和句末标点；UI 测试覆盖悬停手型指针和单击发射 `urlActivated`。
终端字体测试覆盖 CJK 字符范围判断和中文回退像素字号收敛。
终端输入测试覆盖 4 MiB 粘贴拒绝、PTY 写缓冲上限、超过后端容量后的有界排队和排空，以及内置 SSH 输入缓冲反馈信号。
标签页测试覆盖右键重命名、复制标签页的分屏布局、最近关闭标签页恢复、终端标题不覆盖自定义标题，
以及自定义标题的保存与裁剪。
`test_splitpane` 验证嵌套分屏中的窗格最大化/还原、隐藏分支保持分屏树和分屏比例、定向焦点切换跳过隐藏窗格，
以及关闭最大化窗格后恢复其余窗格；`test_shortcutbindings` 验证最大化的默认快捷键。
`test_tabmenu` 验证标签重命名快捷键，`test_shortcuts` 验证默认绑定。
`test_builtinssh_integration` 会在本地启动用户态 sshd，验证公钥认证、known_hosts 复用、
两级跳板转发，libssh2 SFTP 与系统 sftp 的目录读取、文件上传/下载、创建目录、重命名和删除，以及系统 sftp
复用已有 OpenSSH ControlMaster 连接，以及系统 SFTP 的上传/下载进度；还验证 OpenSSH 与内置 SSH 的
本地/远程/动态隧道、内置隧道的并发客户端、端口冲突反馈和 SOCKS5 用户名/密码认证。由于构建沙盒的 `/dev/pts` 权限限制，
该测试以不请求远端 PTY 的模式运行；真实远端的 PTY shell 需在目标机器验证。
界面测试还使用受控的 ssh 进程验证运行中断线自动重连的重试链、指数退避、状态文本和次数上限；
真实 OpenSSH 会话测试验证控制套接字就绪后的 `sessionEstablished` 信号；`test_homepage` 验证隧道自动启动
只启动标记为自动启动的隧道、验证隧道管理窗口以无模态方式打开，并使用受控 `ssh` 脚本验证 OpenSSH
隧道认证失败后自动打开终端并在 ControlPath 就绪后重试。
`test_sshkeyboardinteractive` 验证多 prompt、取消、空响应及数量/长度限制；
`test_profileeditor` 验证内置认证方式入口与键盘交互提示对话框。构建沙盒的 sshd 没有可用的 PAM/OTP
设备；开发时使用自定义 PAM 模块在真实 sshd 上验证了 libssh2 多轮提示与自动认证流程，生产 PAM/OTP
环境仍应在目标环境验证。
`test_sshconfigimport` 还使用受控 `ssh -G` 脚本验证生效配置解析和错误路径，
`test_profileeditor` 验证主机编辑器的解析按钮与结果展示。
