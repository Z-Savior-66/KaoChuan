# 服务端上线说明（HTTPS 强制）

> **历史说明，部分内容已过时。** 请以 [授权安全修复与部署说明](../docs/授权安全修复与部署.md) 为准。客户端已不支持通过 `insecure=1` 跳过验证；启用证书指纹后更换证书也需要重新构建并分发客户端。不要根据本文重新生成或覆盖正在使用的证书。

> 版本：强制 HTTPS ｜ 证书缺失自动生成 ｜ 替换 exe 即可升级

## 一、升级现网（已有 config.json / data/）

```powershell
# 1) 停掉正在跑的 server.exe（Ctrl+C 或结束进程）
Stop-Process -Name server -ErrorAction SilentlyContinue

# 2) 覆盖 server.exe（用本包里的）

# 3) 改 listen（config.json）
#    "listen": "0.0.0.0:8443"

# 4) 启动
cd C:\apotheosis
.\server.exe -config config.json
```

启动时会发生三件事（不用你手工做）：

1. `certs\cert.pem` / `certs\key.pem` 不存在 → **自动生成自签证书**
   （SAN 覆盖 `public_host` 的主机名 + 127.0.0.1 + 本机所有网卡 IP）
2. 两个路径**自动写回** config.json
3. **只监听 HTTPS**，明文 HTTP 请求会被拒绝：
   `Client sent an HTTP request to an HTTPS server.`

日志里看到这行就是成功：

```
HTTPS listening on 0.0.0.0:8443  (public 43.142.96.150)
```

## 二、放行端口

```powershell
New-NetFirewallRule -DisplayName "Apoth8443" -Direction Inbound -Protocol TCP -LocalPort 8443 -Action Allow
```

腾讯云控制台 → 防火墙 → 加 TCP **8443**。

## 三、验证

```powershell
curl.exe -k https://43.142.96.150:8443/healthz      # {"ok":true,...}
curl.exe    https://43.142.96.150:8443/healthz      # 证书不受信 → 正常（自签）
curl.exe    http://43.142.96.150:8443/healthz       # 被拒绝 → 证明只跑 HTTPS
```

响应头应包含：

```
Strict-Transport-Security: max-age=31536000
X-Content-Type-Options: nosniff
X-Frame-Options: DENY
Referrer-Policy: no-referrer
```

## 四、后台

`https://43.142.96.150:8443/admin`

- 自签证书浏览器会警告 → 高级 → 继续访问
- **上了 HTTPS 后，把 config.json 里的 `"admin_cookie_insecure": true` 删掉**（恢复 Cookie 的 Secure 保护）

## 五、客户端要跟着改

```ini
; launcher.ini 与 license.ini
server=https://43.142.96.150:8443
insecure=1
```

`insecure=1` 表示接受自签证书。要彻底干净就上域名 + Caddy，然后把它改回 `0`：

```caddyfile
apoth.你的域名.com {
    reverse_proxy 127.0.0.1:8080
}
```

## 六、换成自己的证书（有域名时）

```json
"listen": ":443",
"tls_cert": "certs/fullchain.pem",
"tls_key": "certs/privkey.pem"
```

证书换成受信任的之后，客户端 `insecure` 改回 `0`，浏览器也不再报警。

## 七、手工操作（可选）

```powershell
# 重新生成自签证书（覆盖旧的）
.\server.exe tls-selfsign -host 43.142.96.150 -out certs

# 换管理员口令
.\server.exe -reset-admin -config config.json

# 解除全部封禁
.\server.exe -unban-all -config config.json
```

> 这三个也都能在后台 UI 里做（设置页 / 封禁页），日常不需要停服务。

## 八、端口与协议对照

| 项 | 值 |
|---|---|
| 监听 | `0.0.0.0:8443`（TLS 1.2+） |
| 客户端 API | `https://<host>:8443/v1/*` |
| 后台 | `https://<host>:8443/admin` |
| 证书 | `certs/cert.pem` + `certs/key.pem`（自签，10 年） |
| 数据 | `data/store.json` + `certs/` + `config.json` |
