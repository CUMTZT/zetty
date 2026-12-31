# Zerminal 升级服务器部署与发布说明

当前升级服务器部署在 `47.94.215.223`（Debian 13 + Nginx 纯静态只读服务），SSH 端口 `12022`。

## 1. 公网接口

- 健康检查：`http://47.94.215.223:18080/healthz`
- 版本清单：`http://47.94.215.223:18080/zerminal/latest.json`（`Cache-Control: no-cache, max-age=60`）
- 清单签名：`http://47.94.215.223:18080/zerminal/latest.json.sig`（Ed25519 原始签名）
- 校验摘要：`http://47.94.215.223:18080/zerminal/SHA256SUMS.txt`
- 安装包目录：`http://47.94.215.223:18080/zerminal/releases/<version>/<filename>`（不可变长期缓存）

Nginx 配置模板：[deploy/nginx-zerminal-updates.conf](../deploy/nginx-zerminal-updates.conf)（已部署至 `/etc/nginx/sites-available/zerminal-updates`）。

## 2. Ed25519 签名密钥

- 私钥（**仅本地保存，务必离线备份，绝不提交到仓库或上传到服务器**）：
  `~/.config/zerminal-release/update_signing_ed25519.pem`（权限 `0600`）
- 公钥（可公开，后续内置到 Zerminal 客户端用于验签）：
  `~/.config/zerminal-release/update_signing_ed25519.pub.pem`

首次初始化密钥：

```bash
./scripts/publish-update.sh --init-key
```

## 3. 一键发布新版本

```bash
# 自动发现目录内的 .deb / .dmg / .msi 并上传、原子切换 latest.json
./scripts/publish-update.sh \
  --version 0.2.0 \
  --from-dir ./dist \
  --notes "修复若干问题并优化渲染性能"
```

也可以显式指定单个或多个产物：

```bash
./scripts/publish-update.sh \
  --version 0.1.0 \
  --artifact linux-amd64-deb=./build-deb-amd64/packages/zerminal_0.1.0_amd64.deb \
  --notes "首个可分发测试包"
```

### 多平台分批增量发布（例如补充 Windows MSI）

如果某版本（如 `0.1.1`）已经发布了 Linux 包，后续补发 Windows `.msi` 或 macOS `.dmg` 时，请加上 `--merge-remote`，保留同版本已有的其他平台条目与更新说明（若版本号不同则不会混入旧版本链接）：

```powershell
# 在 Windows 机器上构建 MSI（需要 Qt 6 MSVC x64 + vcpkg openssl/libssh2 + .NET 6+）
.\scripts\package-windows.ps1 -OutputDir dist
```

将生成的 `dist\Zerminal-0.1.1-x64.msi` 拷贝到持有 Ed25519 私钥的发布机（不要把私钥复制到 Windows 构建机），执行：

```bash
./scripts/publish-update.sh \
  --version 0.1.1 \
  --artifact windows-x64-msi=./dist/Zerminal-0.1.1-x64.msi \
  --merge-remote
```

也可以用 `--merge-manifest ./old-latest.json` 做本地离线合并测试（配合 `--no-upload`）。

脚本保证：**先上传安装包 → 再上传临时清单与签名 → 远端原子 `mv` 生效**，客户端永远不会读到半成品清单。

## 4. 手动验证签名

```bash
curl -fsS http://47.94.215.223:18080/zerminal/latest.json -o /tmp/latest.json
curl -fsS http://47.94.215.223:18080/zerminal/latest.json.sig -o /tmp/latest.json.sig
openssl pkeyutl -verify -pubin \
  -inkey ~/.config/zerminal-release/update_signing_ed25519.pub.pem \
  -rawin -in /tmp/latest.json -sigfile /tmp/latest.json.sig
```

## 5. 后续建议

- 绑定域名后接入 Let's Encrypt HTTPS（`certbot --nginx`），并同步更新客户端的更新源 URL。
- 即使当前暂时只有公网 IP（HTTP），也必须依赖 Ed25519 签名 + SHA-256 双重校验防篡改。
- 如需让 Debian/Ubuntu 用户直接 `apt upgrade zerminal`，可在同一 Nginx 站点下新增静态 APT 仓库路径。
