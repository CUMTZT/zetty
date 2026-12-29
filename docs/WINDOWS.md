# Windows 构建与运行

## 环境

推荐 Windows 11 x64、Visual Studio 2022 的“使用 C++ 的桌面开发”、Windows 10 SDK 10.0.17763 或更新版本、CMake 3.21+ 和 Qt 6 MSVC x64。终端使用 ConPTY，系统至少需要 Windows 10 1809，实际版本下限还取决于 Qt 套件。

Qt 需要 Core、Gui、Widgets、Concurrent、Test、Windows 平台插件和 `windeployqt.exe`。OpenSSL 和 libssh2 使用相同的 MSVC x64 动态库套件。可在已配置好 vcpkg 的 PowerShell 下执行以下命令，将示例中的 Qt 路径换成本机路径。

```powershell
vcpkg install openssl:x64-windows libssh2:x64-windows
.\scripts\build-windows.ps1 -QtPrefix C:\Qt\6.8.3\msvc2022_64 -DepsPrefix "$env:VCPKG_ROOT\installed\x64-windows"
.\build-win\dist\bin\zerminal.exe
```

也可通过 `ZERMINAL_QT_PREFIX` 和 `ZERMINAL_DEPS_PREFIX` 指定前缀。未设置时脚本使用仓库内的 `.deps` 和 `.deps\conda\Library`。这两个本地目录不随源码分发。依赖前缀需包含 `include`、`lib` 和 `bin`，其中须能找到 libssh2 和 OpenSSL 的头文件、导入库和运行时 DLL。

脚本使用 VS 2022 x64 Release 构建，默认执行 CTest 并部署到 `build-win\dist`。可用 `-BuildDir` 指定新目录，或用 `-SkipTests` 跳过测试。切换 Qt 或依赖套件时请使用新的构建目录。启动时请保留整个 `bin` 目录，包括 `platforms\qwindows.dll`。这是本地运行目录，发布前还需核对第三方许可、签名和干净系统上的依赖。

## 生成 MSI 安装包

在 `build-win\dist` 生成后，可以用 WiX 将整个部署目录打包成中文界面的 x64 MSI：

```powershell
.\scripts\package-windows.ps1
# 只打包已经部署好的 dist，不重新构建：
.\scripts\package-windows.ps1 -SkipBuild
```

- 输出为 `build-win\installer\Zerminal-<版本>-x64.msi`，版本从 `CMakeLists.txt` 读取，可用 `-Version` 覆盖；可用 `-OutputDir` 指定其他输出目录。
- 安装程序默认安装到 `%ProgramFiles%\Zerminal`，文档放在安装目录下的 `doc\`，创建开始菜单和桌面快捷方式；卸载入口位于 Windows“设置 → 应用”。用户配置 `%LOCALAPPDATA%\zerminal` 不会随卸载删除。
- 安装过程为每台计算机安装，会请求管理员权限；支持同一版本重新安装和更高版本升级。
- 打包工具为 WiX Toolset 6.0.2（可用 `-WixVersion` 修改）。首次运行会从 NuGet 下载 WiX 到 `.deps\wix\<版本>`，并把中文 UI 扩展缓存到 `build-win\installer\work\.wix`；需要 .NET 6 或更高版本的运行时。离线环境可用 `-WixPath` 指向已有的 `wix.exe`。
- 其他参数与构建脚本一致：`-QtPrefix`、`-DepsPrefix`、`-BuildDir`、`-SkipTests`。
- 生成的 MSI 未签名；正式分发前应使用 `signtool` 签名，否则 Windows SmartScreen 可能提示未知发布者。

## 使用 WSL

- 点击标签栏“＋”旁的下拉箭头，选择已安装的发行版，例如“WSL · Debian”。选择“Windows Shell”可在另一个标签页打开本地 Windows 终端。首页的“打开 WSL”按钮也提供相同的发行版选择入口。
- 在“设置 → 终端与启动 → 默认终端”中选择发行版并保存后，“＋”和新建本地终端快捷键会启动该发行版。分屏、复制标签页、重新连接和恢复会话沿用原窗格的发行版。
- WSL 启动目录留空表示 Linux 用户主目录，也可以填写 Linux 绝对路径，例如 `/home/dev`。Windows 与 WSL 的启动目录分开保存。WSL 使用发行版的默认 Shell。
- 需要系统已安装 WSL 和发行版，且 `wsl.exe` 支持 `--cd`。应用不会安装或更改系统默认发行版。可在 PowerShell 用 `wsl.exe -l -v` 查看列表。
- 文件夹按钮通过 `\\wsl.localhost` 打开 Linux 目录。当 Shell 未报告绝对路径时，优先解析提示符中的路径；提示符中的 `~` 路径按当前提示符用户展开为 `/root` 或 `/home/<用户>`。没有可用提示符路径时使用配置的绝对启动目录或发行版根目录。

## 运行行为

- 新建本地终端依次查找 `pwsh.exe`、`powershell.exe`、`%ComSpec%`、`cmd.exe`。设置中的 Shell 可填写可执行文件名或完整路径，例如 `C:\Windows\System32\cmd.exe`。参数不能写进可执行文件路径。
- 默认配置存放在 `%LOCALAPPDATA%\zerminal`。可通过 `--config-dir`、`ZERMINAL_CONFIG_DIR` 或绝对路径 `XDG_CONFIG_HOME` 覆盖。配置、保险库、临时 SSH 配置和上传暂存文件使用仅允许当前用户的访问控制列表。请使用支持 Windows ACL 的本地文件系统。
- 每个窗格的 Windows 原生 Shell 和子进程由独立的 Windows 作业对象管理。关闭确认按 Shell 是否有存活的 Windows 子进程判断，后台进程也会触发提示，Shell 内建命令不会生成独立子进程。WSL 会话的 Linux 进程位于发行版内，Windows 作业对象只能看到 `wsl.exe` 及其辅助进程，无法判断发行版内的前台命令，因此与 SSH 会话一样，关闭 WSL 会话时不基于本地子进程弹出确认。
- 使用系统后端时，需在 PATH 中提供 `ssh.exe` 和 `sftp.exe`。Windows 不自动配置 ControlMaster。系统 SFTP 批处理优先使用密钥或代理，无法读取终端中输入的密码。
- 直连主机初次登录返回认证拒绝时，侧栏用 `ssh -G` 核对目标和允许的认证方式。若双方都允许密码或键盘交互，侧栏会用内置 SFTP 重新校验主机密钥并单独登录。按提示输入密码或使用已保存的保险库凭据。后续浏览和传输复用该 SFTP 会话，终端和已保存的主机配置不变。取消后可点“重新连接”。
- 主机密钥校验失败、只允许公钥、使用跳板或代理、带自定义 SSH 参数、解析到其他地址或端口时，不会自动切换。此时请检查系统 SSH 配置，或在主机设置中明确选择内置后端并配置对应的连接路径。
- 用户 SSH 配置与已知主机文件位于 `%USERPROFILE%\.ssh`。系统配置默认取 `%ProgramData%\ssh\ssh_config`。在带有转义规则的 SSH 参数字符串中，路径可使用正斜杠。内置公钥认证要求同名的 `.pub` 文件。
- SFTP 远端使用 POSIX 路径和权限。下载目录时跳过 Windows 无法表示的名称、链接和特殊文件。已有本地文件只有确认后才会替换。

## 验证范围

Windows 测试包含原生 ConPTY 子进程、Unicode 参数和目录、交互输入、网格缩放、退出状态、输入限额、重启与子进程清理，还覆盖配置和保险库 ACL、SFTP 暂存和提交、系统 SSH 参数解析、终端界面、标签与分屏。依赖 POSIX sshd、FIFO、Unix 域套接字或 shell 脚本替身的部分测试只在 Unix 上运行。
