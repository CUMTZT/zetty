# zerminal

zerminal 是一个面向 **Qt 5 / Qt 6 + C++17** 的现代终端，支持 Linux 与 macOS。Linux 使用无边框自绘窗口，
macOS 使用系统原生标题栏、系统菜单栏和 Command 快捷键；两端共享 JetBrains Mono 字体、多标签与嵌套分屏、
双 SSH 后端（系统 OpenSSH / 内置 libssh2）、多级跳板机、SFTP 文件传输，以及由主密码加密的本地密码保险库。
界面为简体中文，默认采用 Tabby Default 配色：中性深灰底色、蓝色高亮和彩色终端调色板。顶栏管理标签和连接，窗格底部显示状态与常用操作。配置与会话布局自动保存。

![zerminal 终端界面（Tabby Dark，无侧栏）](docs/screenshots/main.png)

## 功能

- **现代界面**：Linux 使用无边框窗口与自绘标题栏，macOS 使用系统标题栏、交通灯和原生菜单栏；标签栏与终端继续自绘。
  提供 7 套主题（Tabby Dark、午夜蓝、Tokyo Night、One Dark、Dracula、Nord、日光），新配置默认使用 Tabby Dark；
  JetBrains Mono 字体，支持字体、字号、行高、光标样式与光标闪烁设置。
  外观设置可预览字体、配色和光标闪烁效果。
  终端使用整数像素单元格宽度；中文回退字体若墨迹高度超过标称字号，会自动缩小，避免中文字号相对西文过大。
- **Tabby 风格主界面**：没有打开的标签时显示居中主界面（首次启动、关闭最后一个标签，或启动时没有可恢复的标签），
  提供应用图标与品牌标题、“新建本地终端”“配置与连接”“设置”快捷入口，底部提供快捷键、关于和版本信息。
  打开标签后自动切回终端，关闭最后一个标签后停留在此页面而不是退出应用。
- **macOS 原生集成**：系统菜单栏（文件/编辑/终端/视图/窗口/帮助）、⌘T/⌘W/⌘C/⌘V/⌘A/⌘Q 等 Command 快捷键、
  原生标题栏和原生 ZDialog 对话框、`zerminal.app` 应用包与 `.icns` 图标。终端输入仍使用物理 Control 作为 Ctrl、
  Option 作为 Meta；`Cmd+Tab` 不再用于标签切换，改用物理 Control+Tab 或 ⇧⌘[ / ⇧⌘]。详见
  [macOS 构建与集成说明](docs/MACOS.md)。
- **Qt 5 / Qt 6**：同一套代码兼容 Qt 5 与最新版 Qt 6；CMake 不锁定 Qt 5 的具体小版本，Linux 上已验证 Qt 5.12、5.15 和 Qt 6.12。
- **连接选择器**　顶栏标签后的 `+` 新建本地终端，点击旁边的连接图标可按主机名、分组和地址搜索，
  通过方向键和 Enter 选择主机，按 Esc 退出。选择器以 Tabby 风格从上方滑入并渐显遮罩，
  顶部显示最近连接（最多 3 个，可清除），再按分组列出全部主机；列表底部提供新建和管理入口。
- **可自定义快捷键**：所有应用快捷键都能在“设置 → 快捷键”中点击输入框重新录制，
  Esc 取消录制，清空或点“恢复默认”恢复默认组合；输入时会提示与其他动作冲突，
  设置写入 `config.json` 的 `shortcuts` 字段，保存并应用后立即生效，无需重启。
- **终端查找**：在活动窗格按 `Ctrl+Shift+F`（macOS 为 `⌘⇧F`）或从终端右键菜单打开内联查找栏，
  支持字面量或正则表达式、区分大小写、上一个/下一个、匹配计数和当前匹配定位；在所有匹配中高亮显示并滚回
  可视区域。正则表达式无效时显示“正则错误”。
  查找范围为终端回滚历史与当前屏幕，软换行会合并为同一逻辑行；尾部空白和被隐藏的字符不参与匹配；
  终端有新输出时结果自动刷新。
- **标签与分屏**　标签仅显示标题。活动标签采用与终端背景衔接的全高平面样式，顶部显示细线；
  鼠标悬停标签时显示关闭按钮。
  右键标签可重命名标签页、复制标签页、关闭当前标签页、关闭其他标签页，或关闭左侧/右侧标签页；
  自定义标题优先于终端标题，清空后恢复终端标题。
  复制标签页会保留分屏布局并重新启动各会话，新标签页插在原标签之后。
  关闭的标签页会保留最近 5 个（仅当前进程内），可用 `Ctrl+Shift+Z` 恢复分屏布局、
  自定义标题和活动窗格。
  拖动标签可调整顺序：标签副本跟随鼠标，其余标签会按插入位置实时让出空位并带缓动动画；
  拖到标签栏左右边缘会自动滚动。
  后台标签收到终端响铃时，会在标签左侧显示提示点，切回该标签后清除。
  关闭窗格、标签页或窗口时，如果本地会话有前台进程，会先弹出确认；
  取消后会话保持运行，避免误退出正在执行命令的会话。SSH 会话默认直接关闭（本地无法可靠判断远端进程）。
  支持多层嵌套分屏，使用 `Ctrl+Shift+方向键`（macOS 为 `Cmd+Shift+方向键`）切换焦点。
  拖动窗格底部左侧的六点手柄（悬停时显示四向移动箭头），可将窗格移到另一窗格的上、下、左、右。
  焦点窗格以主题色细边框标示。底部状态栏显示连接、状态点，空间充足时显示终端列数和行数。
  右侧提供重连、SFTP（仅 SSH）、分屏和关闭操作。重连会重启当前会话。
- **会话恢复**：保存打开的标签、自定义标签标题、分屏树、分隔比例、活动标签和窗口几何信息。默认恢复上次布局，
  并且默认自动重连 SSH 主机；两项行为都可以在设置中关闭。
- **运行中断线自动重连**：已建立的 SSH 会话意外断开时，可按设置自动重试（默认最多 3 次、首次间隔
  2 秒，之后逐次翻倍，最长 60 秒），期间在窗格状态栏和恢复横幅显示重试进度。远端正常退出、主动关闭
  窗格和首次连接失败不会触发自动重连；达到重试上限后保留窗格并可手动重新连接。启动恢复布局时的自动
  重连仍由独立开关控制。
- **双 SSH 后端**：
  - **OpenSSH**：调用系统 `ssh`，支持 `ProxyJump`、多级跳板、`~/.ssh/config`（包含 Include）、额外 ssh 参数和终端内交互认证。
  - **内置 SSH**：使用 libssh2 在本进程内建立连接、转发通道和认证，凭据可以通过主密码加密的保险库保存；
    支持密码、键盘交互/OTP、公钥文件和 SSH Agent 认证。
- **多级跳板机**：跳板机可复用、排序；OpenSSH 后端生成临时 ssh config 串联跳板链，内置后端通过 direct-tcpip 通道逐级转发。
- **SSH 主机分组**：每个 SSH 主机可设置可选分组；“配置与连接”选择器按分组展示，未分组主机集中放在最后；
  设置页的主机条目会显示分组标签。新建/编辑主机时，分组为下拉选择，右侧“新建分组…”按钮可创建新分组并自动选中；
  分组名称会去重、限制为 48 个字符，并拒绝保留名称“未分组”。
- **快速连接**：“配置与连接”选择器提供“快速连接”，可输入 `ssh user@host`、带常用参数的 ssh 命令，或
  `ssh://user@host:port`。解析出的 OpenSSH 连接只用于本次会话，不保存为 SSH 主机，也不参与下次启动的会话恢复；
  `-p`、`-l`、`-i`、`-J`、`-o` 等交互选项会保留；目标后可以附加远端命令（如 `ssh user@host 'uname -a'`），
  命令由远端 shell 执行；不启动终端的选项（如 `-N`、`-W`、`-f`）会被拒绝。
- **SSH 配置导入**：设置页“SSH 主机”提供“从 SSH 配置导入…”，读取 `~/.ssh/config` 及其 Include 中的具体
  Host 别名（跳过 `*`、`?`、否定模式和已存在的主机）。导入后将出现在“SSH 配置”分组中，主机地址保留为别名，
  连接时继续由系统 ssh 解析 HostName、User、Port、IdentityFile 和 ProxyJump 等设置。主机编辑器的“解析”
  按钮可用 `ssh -G` 预览当前主机的有效 HostName/User/Port/IdentityFile/ProxyJump/ProxyCommand。
- **SSH 隧道管理**：“配置与连接”选择器提供“SSH 隧道”，可配置本地转发（`-L`）、远程转发（`-R`）和
  SOCKS 动态转发（`-D`），每个隧道绑定一个 OpenSSH 或内置 SSH 主机并可独立启动或停止。OpenSSH 主机在
  存在已连接终端时优先复用其已认证的 ControlMaster；认证失败且需要交互认证时，会自动打开该主机终端，
  终端认证完成、ControlMaster 就绪后自动重试隧道；
  内置 SSH 主机使用 libssh2 和现有的提示/保险库认证流程，无需预先打开终端。隧道管理窗口为无模态，
  可与终端同时使用。每条隧道可勾选“启动应用时自动启动”，应用启动后会尝试连接；OpenSSH 需要交互认证时
  会自动打开终端并重试，内置 SSH 会按需弹出认证提示。OpenSSH 隧道进程启用
  `ExitOnForwardFailure=yes`，两种后端的本地端口占用、远端拒绝转发和认证失败等原因都会显示在隧道列表中。
  隧道定义保存在 `config.json`；内置动态转发支持 SOCKS5 无认证或用户名/密码认证（RFC 1929，
  IPv4/IPv6/域名 CONNECT），密码不写入配置，可在启动时输入并保存到密码保险库。
  关闭被复用的终端会使依赖它的 OpenSSH 隧道断开；需要长期独立运行的 OpenSSH 隧道应使用密钥或 Agent。
- **内置 SSH 键盘交互 / OTP**：SSH 主机与跳板机的内置认证方式新增“键盘交互 / OTP”，自动认证会查询
  服务器提供的认证方式并按需处理 keyboard-interactive。每轮服务器提示逐项弹出验证对话框，支持多轮提示、
  `echo` 与 `instruction`；OTP 等响应仅用于本次连接，不写入保险库。自动认证在服务器只提供
  keyboard-interactive 时不会先弹出无用的密码提示。
- **连接测试**：设置页的 SSH 主机和跳板机条目提供“测试”按钮，可在保存前测试连通性。SSH 主机按其配置的
  OpenSSH 或内置 SSH 后端建立真实连接，并包含已选的跳板链；OpenSSH 以非交互模式测试，遇到密码或主机密钥
  确认时提示先在终端中连接；内置 SSH 可复用密码保险库并弹出密码、口令或主机密钥确认。跳板机没有独立后端：
  跟随引用它的主机后端测试；未被引用时默认用 OpenSSH（显式配置密码认证时用内置 SSH，并映射到 `jump:` 保险库条目）。
  结果会显示实际使用的后端；例如 OpenSSH 10 服务器只提供 curve25519/ECDH，内置 libssh2 1.8 无法完成握手时，
  OpenSSH 测试仍可正常通过。多级跳板测试按跳执行并报告每一跳的结果、连接阶段（本地配置/密钥、解析主机、
  TCP、SSH 握手、主机密钥、身份认证、跳板转发、终端/命令）和首个失败点，后续跳板标记为未测试。
  中间跳板使用实际连接同一份生成配置和跳板别名，只验证认证与到下一跳的转发，不要求在堡垒机上执行命令；
  OpenSSH 跳板机自身的测试也只验证认证，不执行远端命令；因此像 `MaxSessions 0` 这类只允许转发的堡垒机也能正常通过。前置跳板需要重新建链时，无法定位的失败显示为
  “到该跳的链路失败”，而不是断言目标跳板本身失败；缺少私钥、认证失败、主机密钥校验失败和网络失败分别归入对应阶段。
  只有确认可以通过终端交互继续的情况才显示“需要交互认证”，主机密钥变更、算法不匹配和仅公钥认证被拒等硬失败
  以“连接失败”显示。
- **实时连接状态**：终端在远端认证完成前显示“连接中”，内置 SSH 同时显示逐跳阶段，认证成功后切换为运行状态。
  OpenSSH 根据实际生效的连接共享配置（包括附加参数覆盖）决定是否等待 ControlMaster 套接字；如果共享被禁用或
  无法确认，状态显示为“连接状态未知”，不会无限等待，会话仍可正常使用。内置 SSH 使用逐跳连接进度。
  连接进度显示在窗格底部状态栏，不覆盖终端文字，避免遮挡密码、OTP 或主机密钥确认提示。
- **SFTP 文件传输**：SSH 窗格底部状态栏提供 SFTP 入口，再次点击可关闭侧栏。打开后 SFTP 以可调整宽度的右侧栏与终端并排显示，
  点击终端不会关闭侧栏，打开侧栏也不会抢走终端键盘焦点。可通过面包屑浏览远程目录（列表默认包含隐藏文件/目录）、筛选列表、上传文件或目录、下载文件或目录、
  指向目录的符号链接会按目录显示并可直接进入；
  新建目录和重命名都在列表项内直接编辑（重命名可通过右键菜单或 F2 启动，目标已存在时不覆盖），以及删除文件、空目录和非空目录和符号链接；
  非空目录会在删除前扫描，提示目录非空并在用户确认后递归删除其中全部内容；多选后可通过右键批量删除，
  指向目录的链接只删除链接本身；默认筛选保持按文件名包含匹配，另提供高级搜索，支持正则表达式、通配符（如 `*.py`）
  和递归搜索子文件夹；搜索设有目录、条目和结果预算（默认 2000 个目录、100000 个条目、2000 条结果），
  达到上限时停止并标记结果可能不完整。同一个窗格的终端和 SFTP 使用会话启动时固定的主机/跳板链快照；修改配置不会让已运行
  窗格的两侧指向不同目标，重连时会立即停止并关闭旧 SFTP 侧栏。上传/下载先写同目录临时文件，成功后再提交；
  路径栏可通过双击当前路径或空白处、或按 `Ctrl+L` 切换为路径输入，支持绝对路径、相对路径和 `~`；
  点击其他位置或按 `Esc` 可取消编辑；路径栏提供后退/前进按钮，支持 `Alt+←`/`Alt+→` 和鼠标侧键按访问历史返回；
  右键菜单“移动到…”可把条目移动到输入的目标目录。
  目录可递归上传到当前远端目录，或下载到尚不存在的本地目录；上传前会拒绝远端同名条目，符号链接和特殊文件会跳过；下载结束后会在状态栏提示跳过的条目数量。
  SFTP 侧栏支持内部复制/粘贴：右键条目或按 `Ctrl+C`（macOS 为 `⌘C`）复制选中项，切换到目标目录后
  在空白处或任意条目上右键选择“粘贴”，或按 `Ctrl+V`（macOS 为 `⌘V`）。同目录复制和目标重名时会自动生成
  “` (副本)`”名称而不覆盖现有条目；目录会递归复制，符号链接和特殊文件会跳过。复制通过本地临时文件下载后再上传，
  过程包含扫描、下载、创建目录和上传阶段并显示进度；创建目录或上传失败时会自动清理本次新建的远端文件和目录，
  清理失败时在错误信息中提示。关闭侧栏或连接中断会中止复制。
  拖拽上传优先使用复制动作，并兼容旧版 Peony 仅提供移动动作的外部拖拽（仍按复制语义上传）；下载覆盖会拒绝链接、FIFO、目录等非普通目标；
  支持把本地文件或目录直接拖到 SSH 终端窗格（上传到终端当前目录）或 SFTP 侧栏（上传到侧栏当前目录）；目录会递归上传并跳过符号链接和特殊文件；
  覆盖前须确认授权，默认不覆盖，替换时保留旧文件权限；系统 SFTP 未授权提交使用服务端原子不覆盖操作，不能保证时保留原路径并报错。
  系统 SFTP 会在后台线程验证并复制普通源文件到仅所有者可访问的暂存副本，后台复制失败或取消由 worker 自行清理，
  成功后再把清理责任交给 GUI；终端 OpenSSH master 短暂保留已认证连接，保证重连后的后台清理仍能复用旧连接；
  关窗时会在事件循环存活期间关闭 SFTP，逐窗格停止进程与最后的远端清理共用 2 秒主动等待预算；该预算不覆盖
  事件循环结束后的进程析构等待。确认退出后才拒绝新的 SSH 认证提示，取消关窗不会打断会话认证。
  批量下载会按目标文件系统的大小写规则拒绝批内同名文件，对已有目标文件先确认，避免失败、取消或同目录重名时破坏原文件；
  取消下载时先确认传输进程退出，再清理本地暂存，不提交半成品。
  侧栏底部显示传输进度、百分比和已传/总大小。窄侧栏会自动隐藏修改时间/权限列，
  优先保证文件名可见。打开侧栏时优先定位到终端当前工作目录（通过 OSC 7 或 OSC 1337;CurrentDir 的 shell
  integration 上报）；没有上报或目录不可访问时回退到 SFTP 主目录。
  OpenSSH 主机使用系统 `sftp`，并复用已连接终端的 OpenSSH 连接（包括跳板链和交互式认证）；
  内置 SSH 主机使用 libssh2 SFTP。
- **密码保险库**：PBKDF2-HMAC-SHA256（210000 次迭代）+ AES-256-GCM，文件权限 0600；主密码不会写入磁盘。
  支持创建、解锁、锁定、修改主密码和删除条目；内置 SSH 与需要认证的 SOCKS5 隧道密码可保存于此。
- **自研 VT 终端引擎**：UTF-8、宽字符与组合字符、回滚缓冲、alternate screen、滚动区域、
  SGR 256/真彩色、标题与 cwd OSC（OSC 7 / OSC 1337）、鼠标报告、bracketed paste、DECSCUSR 光标等。
- **剪贴板与鼠标**：默认选中后点击选中区域复制，右键直接粘贴（Shift+右键打开菜单），支持括号粘贴、中键粘贴和滚轮回滚；
  终端持续输出或回滚历史裁剪时，选区会按被移除的旧行自动校正，向上滚动查看历史时视图锚点保持不变；
  仅当选区被裁掉、备用屏切换、终端重置或列宽变化时清空选区。单次粘贴超过 4 MiB 会明确拒绝并提示；
  输入积压过多时拒绝新增数据并保留已排队内容，不再静默清空或丢弃输入。
  终端中的 http/https/ftp 链接和 `www.` 开头的网址在鼠标悬停时显示下划线和手型指针，单击即可打开；Shift+右键菜单也提供“打开链接”。
- **配置安全**：JSON 原子写入、字段规范化与数量/深度限制；损坏的配置文件会在启动时备份后回退默认值。

## 截图

无标签时的 Tabby 风格主界面。

![zerminal 主界面](docs/screenshots/home.png)

外观设置：主题卡片和终端字体/光标设置。

![外观设置](docs/screenshots/settings-appearance.png)

[查看日光主题](docs/screenshots/daylight.png)

从顶栏连接图标打开搜索面板，可按最近连接或分组选择 SSH 主机。

![配置与连接选择器](docs/screenshots/profile-selector.png)

SSH 主机编辑器：同时展示分组、内置 SSH、跳板机和公钥认证。

![SSH 主机编辑器](docs/screenshots/profile-editor.png)

SSH 窗格右侧的 SFTP 侧栏：面包屑路径、目录列表、筛选/新建目录/上传/下载/删除操作和传输进度。

![SFTP 右侧栏](docs/screenshots/sftp-panel.png)

拖动分屏手柄时，其他窗格会显示四向落点；每个方向的触发范围占对应边长的 2/5
（中间 1/5 不触发），松开即可按上/下/左/右方向重排当前标签页内的拆分。

![拖动分屏手柄](docs/screenshots/pane-drag.png)

选择私钥文件时使用非原生 Qt 文件对话框，隐藏文件和隐藏目录（包括 `.ssh`）始终显示；
标准 Qt 文件对话框会使用可用的简体中文翻译。

![私钥文件浏览](docs/screenshots/file-dialog.png)

主界面截图使用 Linux 自绘标题栏；其余截图来自 macOS 上的 Qt 内容区，使用示例主机、文件和终端输出，不含系统标题栏。

## 构建与运行

项目同时支持 Qt 5 与 Qt 6；CMake 不锁定 Qt 5 的具体小版本：未指定主版本时优先查找 Qt 6，找不到再使用 Qt 5。
已在 Linux 上用 Qt 5.12.12、Qt 5.15.13 和 Qt 6.12.1 完成构建与测试。可通过 `ZERMINAL_QT_MAJOR` 强制选择 5 或 6，
通过 `ZERMINAL_QT_PREFIX` 指定任意 Qt 前缀。

Kylin V10 SP1 可以使用仓库的 `.deps/` Qt 5.12 开发套件，但它只是可选的本地依赖套件，不代表应用锁定 Qt 5.12。

### Linux（一键流程）

```bash
./scripts/bootstrap-qt5-dev.sh   # 仅在缺少 .deps/ 开发套件时执行（银河麒麟）
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

说明：

- `bootstrap-qt5-dev.sh` 会优先使用 `.deps/debs/` 中已有的 `.deb` 文件；缺少时会用 `apt-get download`
  下载。如果环境无法联网，可以手动把以下包放入 `.deps/debs/` 后重新运行脚本：
  `qtbase5-dev`、`qtbase5-dev-tools`、`qt5-qmake`、`qtchooser`、`libssl-dev`、`libssh2-1-dev`、
  `openssh-server`（仅集成测试使用）。
- Linux 构建脚本默认 `ZERMINAL_QT_MAJOR=5` 并优先使用 `.deps/qt5`；其他 Qt 版本见下一节。
- 默认构建目录是 `build/`，产物为 `build/zerminal`。可用环境变量覆盖：
  `ZERMINAL_BUILD_DIR`、`CMAKE_BUILD_TYPE`、`JOBS`、`ZERMINAL_BUILD_TESTS`。
- Linux 下需要 OpenSSL、libssh2 开发文件（或使用 `.deps` 套件），以及 CMake、C++17 编译器。Kylin V10 SP1
  已提供运行时库，缺少 Qt 头文件时由 `bootstrap-qt5-dev.sh` 补齐。
- `scripts/run.sh` 只在构建确实使用 `.deps/qt5` 时设置本地库路径；否则使用系统/自定义 Qt 的运行时路径。

### 使用其他 Qt 版本

```bash
# 任意 Qt 5 开发套件；不固定为 5.12（已验证 5.15）
ZERMINAL_QT_MAJOR=5 ZERMINAL_QT_PREFIX=/path/to/Qt/5.15.13/gcc_64 ./scripts/build.sh

# Qt 6（已验证 6.12）；使用系统 Qt 6 时可省略 ZERMINAL_QT_PREFIX
ZERMINAL_QT_MAJOR=6 ./scripts/build.sh
ZERMINAL_QT_MAJOR=6 ZERMINAL_QT_PREFIX=/path/to/Qt/6.12.1/gcc_64 ./scripts/build.sh
```

- `ZERMINAL_QT_PREFIX` 指向 Qt 开发套件前缀；系统 Qt 5 通常可直接使用 `ZERMINAL_QT_PREFIX=/usr`。
  CMake 还需能找到 OpenSSL 与 libssh2 的开发文件。
- 使用系统 Qt 时，请安装对应发行版的 Qt 5/6 基础开发包、OpenSSL 开发包和 libssh2 开发包。
- `ZERMINAL_QT_MAJOR` 留空时，Linux 脚本默认 5，macOS 脚本默认 6；直接调用 CMake 时则先找 Qt 6、再找 Qt 5。
- 额外可用变量：`ZERMINAL_MACOS_ARCH`（如 `arm64`、`x86_64` 或 `arm64;x86_64`）、
  `ZERMINAL_MACOS_MIN_VERSION`、`ZERMINAL_CODESIGN_IDENTITY`。

### macOS

macOS 需要 Xcode 命令行工具和 Homebrew。Qt 6.12 LTS 的官方平台要求是 macOS 14.4+ 与 Xcode 16+；
旧版 Qt 6/Qt 5 可面向较旧的 macOS。

```bash
xcode-select --install
brew install cmake ninja qt openssl@3 libssh2
./scripts/build.sh
./scripts/test.sh
./scripts/run.sh
```

- macOS 默认 Qt 6，产物为 `build/zerminal.app`；`ZERMINAL_QT_MAJOR=5` 可搭配 Homebrew `qt@5` 使用。
- 支持 Apple Silicon 与 Intel，默认按本机构建。通用二进制要求 Qt、OpenSSL、libssh2 同时包含两个架构。
- `./scripts/package-macos.sh` 会在 `build/dist/zerminal.app` 生成独立的本地签名包，保留开发构建。实际最低系统版本取决于程序及随包动态库，详见打包日志。
- 原生窗口/菜单、快捷键、打包、最低系统版本和已知限制详见 [docs/MACOS.md](docs/MACOS.md)。

### 手动 CMake

```bash
# 使用指定 Qt 6 前缀
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DZERMINAL_QT_MAJOR=6 \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.12.1/gcc_64

# 使用仓库内 Kylin Qt 5 套件（显式选择 Qt 5）
cmake -S . -B build-kylin -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DZERMINAL_QT_MAJOR=5 \
  -DCMAKE_PREFIX_PATH="$PWD/.deps/qt5/usr;$PWD/.deps/extra/usr"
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
3. `$XDG_CONFIG_HOME/zerminal`（如果设置）
4. macOS：`~/Library/Application Support/zerminal`；Linux：`~/.config/zerminal`

其中包含：

- `config.json`：外观、终端、SSH、会话恢复与断线重连策略、窗口、SSH 主机、跳板机、SSH 隧道、最近连接和已保存的分屏布局。
- `vault.json`：主密码加密后的凭据保险库（文件权限 0600）。

配置采用原子写入。加载时会规范化主题、字号、行高、SSH 后端/认证方式、主机分组、主机与跳板机引用，
裁剪失效的最近连接并限制标签/窗格数量和布局深度。若 `config.json` 无法解析，程序会先把它重命名为
`config.json.corrupt-<时间戳>`，然后以默认配置启动。

`ZERMINAL_KNOWN_HOSTS` 可以覆盖内置 SSH 后端、系统 SFTP 和连接测试使用的 known_hosts 路径；未设置时使用 `~/.ssh/known_hosts`。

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
选择器底部的“快速连接”“SSH 隧道”“新建 SSH 主机…”和“管理 SSH 主机…”分别提供临时连接、隧道管理、
快速新建和完整管理入口；
跳板机与密码保险库在设置中管理。

### 内置 SSH 的已知限制

内置后端使用的系统 libssh2 版本为 1.8.0。该版本在当前 Kylin 构建中不支持 Ed25519 主机密钥；
服务器需要使用 RSA/ECDSA 主机密钥。现代 OpenSSH `openssh-key-v1` 私钥格式也可能无法被 libssh2 直接读取，
此时建议使用 ssh-agent 或切换到 OpenSSH 后端。内置后端支持 keyboard-interactive / OTP
（服务器需实际启用 PAM/OTP 等 keyboard-interactive 认证方式；自动认证会查询服务器声明的方式，
并按需进入多轮验证）；OTP 响应不会写入保险库。
该版本的 SFTP 编译只支持 DH group 系列的旧密钥交换；只提供 curve25519/ECDH 等现代算法的服务器
（例如 OpenSSH 10）必须使用 OpenSSH 后端。需要这些能力时请使用 OpenSSH 后端。

SFTP 会按主机后端选择传输实现：OpenSSH 主机使用系统 `sftp`，并在 OpenSSH 终端启动时启用连接共享
（ControlMaster）；终端连接建立后打开 SFTP 会复用该连接，因此密码、私钥口令、跳板链和交互式认证都不需要再次输入。
内置 SSH 主机继续使用 libssh2 SFTP，认证与终端共用同一套提示/保险库流程。若 OpenSSH 主机没有已连接的终端且需要交互式密码，
SFTP 会因为批处理模式无法提示密码而失败；先连接该主机的终端即可。SFTP 当前支持文件级上传、文件和目录递归下载、目录浏览、筛选、
新建目录、重命名、路径输入跳转、移动到目录以及删除文件/空目录。传输时 SFTP 侧栏底部状态栏显示当前文件、百分比、已传/总大小和进度条；OpenSSH 后端的进度
通过查询远端文件大小更新（上传）或本地文件增长更新（下载），内置后端由 libssh2 直接报告字节进度。

SSH 隧道定义保存在配置的 `tunnels` 列表中，由 `SshTunnelManager` 按主机后端选择传输。OpenSSH 主机由独立的
短生命周期 `ssh -N` 后台进程承载：当存在与隧道主机及跳板链快照匹配的已运行 OpenSSH 终端时，隧道进程使用
`ControlMaster=no` 复用该终端的 ControlPath，否则使用 `BatchMode=yes` 独立连接，适合密钥或 Agent 认证；
需要密码、OTP 等交互认证时，隧道认证失败后主窗口会自动打开该主机终端，待终端的 ControlMaster 就绪后
自动重试隧道；若已有正在启动或运行的同主机终端，则等待已有终端认证而不重复打开。OpenSSH 隧道进程使用 `ExitOnForwardFailure=yes`，
本地 `-L`/`-D` 监听端口或远端 `-R` 监听端口不可用时会退出并把失败原因反馈到隧道列表。

内置 SSH 主机由 `BuiltinSshBackend` 在 worker 线程中建立 libssh2 连接链，公钥/密码/私钥口令/主机密钥/OTP
提示复用主窗口的提示与保险库流程，因此不需要预先打开终端；本地与动态转发由 worker 监听本地端口并复用同一个
libssh2 会话转发多个客户端连接，远程转发通过 libssh2 的远端监听回调完成。内置动态转发支持 SOCKS5 无认证或
用户名/密码认证（RFC 1929，IPv4/IPv6/域名 CONNECT）；密码在启动隧道时通过主窗口的提示流程输入，可选择保存到
密码保险库，不写入 `config.json`。OpenSSH 的 `-D` 不提供本地 SOCKS5 认证，因此用户名/密码认证仅用于内置 SSH
隧道。标记为自动启动的隧道会在应用启动后尝试连接；管理窗口为无模态，可保持打开。OpenSSH 隧道认证失败时
会自动打开主机终端并在认证完成后重试，内置 SSH 隧道会按需弹出认证提示。关闭窗口时会停止本程序启动的全部隧道。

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

下表是 Linux 的常用快捷键。macOS 上应用快捷键使用 Command，终端输入仍使用物理 Control；
例如 ⌘T/⌘W/⌘C/⌘V/⌘A/⌘Q，标签切换使用物理 Control+Tab 或 ⇧⌘[ / ⇧⌘]。完整对照见
[docs/MACOS.md](docs/MACOS.md)。

| 快捷键 | 动作 |
| --- | --- |
| `Ctrl+Shift+T` | 新建本地终端标签 |
| `Ctrl+Shift+W` | 关闭当前窗格；只剩一个窗格时关闭标签页 |
| `Ctrl+Shift+Z` | 恢复最近关闭的标签页 |
| `Ctrl+Shift+E` | 向右分割窗格 |
| `Ctrl+Shift+O` | 向下分割窗格 |
| `Ctrl+Shift+方向键` | 在窗格间切换焦点 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 下一个 / 上一个标签 |
| `Ctrl+PgDown` / `Ctrl+PgUp` | 下一个 / 上一个标签 |
| `Ctrl+,` | 打开设置 |
| `Ctrl+Shift+=` / `Ctrl+Shift+-` / `Ctrl+Shift+0` | 放大 / 缩小 / 重置终端字体 |
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | 复制 / 粘贴选中文本 |
| `Ctrl+Shift+F` | 在当前终端中查找 |
| `Shift+Insert` | 粘贴 |

以上为默认值，均可在“设置 → 快捷键”中修改；版本、配置路径与许可证信息位于“设置 → 关于”。

终端内的鼠标选择、双击选词、点击选中区域复制、中键粘贴、右键直接粘贴
（Shift+右键打开菜单：复制、粘贴、全选、清空回滚、分屏、重新连接、关闭窗格）
以及窗格底部的重新连接按钮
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
- 无标签主界面、关闭最后一个标签返回主界面、已有会话恢复时跳过主界面，以及嵌套分屏交替拆分与关闭；
- 标签页右键菜单的重命名、复制与关闭当前/其他/左侧/右侧标签行为、最近关闭标签页恢复，
  以及自定义标题随会话保存和恢复；
- 标签页宽度统一、拖动重排序（含拖动中实时补位动画）、边缘自动滚动、后台标签响铃提示和主窗口标签顺序同步；
- 配置与连接选择器的最近连接分组、清除入口、主机选择和弹出定位；
- 运行中前台进程/SSH 会话的关闭确认（取消与确认关闭）及前台作业检测；
- 终端 Tab 补全按键传递（Tab 不再被窗口焦点切换拦截）；
- 终端点击选中区域复制、右键粘贴以及旧配置的剪贴板默认值迁移；
- 终端流式输出期间的选区保持与滚动锚点校正（回滚裁剪后选区与视图锚定到原内容，切换备用屏时清空选区）；
- 终端大粘贴拒绝（4 MiB 上限）以及 PTY 输入队列达到上限时拒绝新数据并保留已有队列；
- SSH 主机/跳板机连通性测试（OpenSSH 成功、失败、需交互认证、跳板 BatchMode、逐跳诊断与阶段分类，
  缺少私钥与主机密钥失败分类，硬失败不标记为需要交互，内置 SSH 失败路径与逐跳进度信号）；
- 真实 OpenSSH 跳板链回归（只允许转发的 `MaxSessions 0` 跳板仍可通过完整链路和跳板机自身测试，跳板探测使用生成别名路径）；
- 终端连接状态（OpenSSH 在控制套接字出现前保持连接中，附加参数禁用连接共享时显示状态未知但会话仍正常，
  共享配置优先级由实际参数决定）；
- 快速连接（`ssh user@host`、常用 ssh 参数、目标后远端命令、`ssh://`、错误输入、快速连接窗格不写入配置）和 SSH 配置别名导入
  （Include、通配符过滤、别名去重、导入对话框选择）；
- SSH 配置别名解析预览（`ssh -G` 输出解析、字段展示、错误路径与主机编辑器集成）；
- SSH 隧道管理（配置读写与规范化、OpenSSH 与内置 SSH 的本地/远程/动态转发、本地与远端端口冲突反馈、
  内置动态转发的 SOCKS5 用户名/密码认证、OpenSSH 认证失败自动打开终端并重试、隧道编辑器、选择器入口、
  无模态管理窗口和启动时自动启动）；
- SSH 运行中断线自动重连（已建立会话意外退出后按配置重试与退避、重试状态与次数上限、正常退出与关闭设置不重连）；
- 内置 SSH keyboard-interactive（多 prompt、echo/instruction、空响应、取消、数量和响应长度限制，以及认证方式 UI）；
- ZDialog 长文本消息的换行与高度布局；
- SSH 主机分组下拉选择、新建分组对话框和分组名称校验；
- 快捷键默认值、用户覆盖、非法值回退、冲突检测与配置读写，以及修改后立即生效；
- 终端查找（回滚历史与屏幕匹配、软换行逻辑行、大小写切换、宽字符列映射、尾部空白与隐藏字符、
  正则表达式及错误提示、结果导航和快捷键打开查找栏）；
- 终端中文回退字体识别与字号自动收敛；
- 终端链接识别（http/https/ftp、`www.` 网址、软换行、括号路径和句末标点）以及悬停/单击信号；
- 会话启动器（内置 SSH 计划、缺少用户名校验）；
- 系统 SFTP 目录输出解析（无需 sshd，覆盖绝对路径、空格和符号链接），以及高级搜索的正则、递归与非递归匹配、
  目录/条目/结果数量上限和截断提示；
- SFTP 新建目录、重命名、路径输入跳转、“移动到…”（覆盖系统 `sftp`、内置 libssh2 后端和侧栏内联编辑流程）、
  状态栏 SFTP 按钮再次点击关闭侧栏、侧栏内复制/粘贴（目录递归、自动副本命名、跳过符号链接、上传失败），
  复制失败回滚新建目标、访问历史后退/前进，以及递归目录上传/下载、非空目录递归删除和多选批量删除
  （符号链接只删除链接本身，使用伪 `sftp` 测试）；
- 会话端点快照隔离、重连停止旧 SFTP 与在途传输、传输暂存提交、覆盖授权与权限保留、隐藏文件与同名/已有文件处理，
  本地/远端源文件类型与实际描述符校验，终端与 SFTP 侧栏的本地文件和目录拖拽上传（含旧版 Peony 的 MoveOnly 兼容载荷），以及终端替换后的旧主连接清理；
- 内置 SSH 集成测试（使用本地用户态 `sshd` 验证认证、known_hosts 复用、两级跳板、libssh2 与系统 sftp 文件传输、
  OpenSSH 连接共享、系统 SFTP 传输进度，以及 OpenSSH/内置 SSH 本地、远程、动态隧道，内置隧道的并发客户端和
  端口冲突反馈、SOCKS5 用户名/密码认证与密码提示路径）。

Linux 上集成测试会在 `.deps/openssh-server/usr/sbin/sshd` 可用时自动运行。macOS 默认将该套件标为
`Skipped`，使用 `ZERMINAL_TEST_SSHD=/usr/sbin/sshd ./scripts/test.sh` 可启用它。
在 macOS arm64、Qt 6.12.1 环境已运行全部 8 个测试目标。平台验证范围见 [docs/MACOS.md](docs/MACOS.md)。

## 项目结构

```text
src/core/      配置、会话启动、SSH 命令构建、PTY、终端引擎、保险库、内置 libssh2 后端
src/ui/        自绘界面组件、ZDialog、编辑器、设置、主窗口
src/ui/*.ui    Qt Designer 静态表单（混合方案）
tests/         Qt Test 核心测试与 SSH 集成测试
scripts/       依赖引导、构建、运行、测试与 macOS 打包脚本
assets/        字体、图标、icns、Info.plist 模板、桌面入口
resources/     Qt 资源清单
docs/          架构说明、macOS 说明与截图
```

更详细的设计说明见 [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)；macOS 构建与原生集成说明见
[docs/MACOS.md](docs/MACOS.md)。

## 字体许可

项目内置 JetBrains Mono 字体，依据 SIL Open Font License 1.1 分发；许可证文件见
`assets/fonts/OFL.txt`。Linux 的 `cmake --install` 安装结果会附带 `JetBrainsMono-OFL.txt`；
由 `scripts/package-macos.sh` 生成的 `zerminal.app` 会将其放在
`Contents/Resources/Licenses/JetBrainsMono-OFL.txt`。

## 图标许可

顶栏和窗口控制图标来自 [Tabby](https://github.com/Eugeny/tabby) 源码（MIT License，许可证见
`assets/icons/tabby/LICENSE`），包括新增标签、配置与连接、设置齿轮、关闭/勾选、上传/下载图标以及窗口控制形状。
当前主要操作图标由 QPainter 绘制，文件与链接图标采用 [Line Awesome](https://icons8.com/line-awesome)（基于 Font Awesome 5 的线条版本，
MIT / Good Boy License）；许可证见 `assets/fonts/LineAwesome-LICENSE.md`。
Linux 安装结果和 macOS 应用包会同时附带 `LineAwesome-LICENSE.md` 与 `Tabby-Icons-LICENSE.txt`。
