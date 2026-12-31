# Zerminal Peony（银河麒麟 / UKUI 文件管理器）右键菜单插件

为 Peony 文件夹右键菜单、文件夹空白处右键菜单及桌面右键菜单添加一级选项 **“通过 Zerminal 打开”**，调用 `zerminal --dir <目录>` 启动本地终端标签页。

## 编译

需要 `libpeony-dev`（版本需与系统 `libpeony3` 一致）及 Qt 5 开发包：

```bash
sudo apt install libpeony-dev
cmake -S integrations/peony -B build-peony -DCMAKE_BUILD_TYPE=Release
cmake --build build-peony
```

## 安装与生效

```bash
sudo cp build-peony/libpeony-menu-plugin-zerminal.so /usr/lib/x86_64-linux-gnu/peony-extensions/
peony -q
```

（重新打开文件管理器即可看到 **“通过 Zerminal 打开”**；如需卸载，删除该 `.so` 并重启 `peony`。）

> 请确保已安装支持 `--dir` 参数的 Zerminal 版本。
