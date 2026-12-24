# Apotheosis 授权服务端

> 注意：原文包含旧协议与旧部署示例。当前安全修复、构建参数和迁移要求以 [授权安全修复与部署](../docs/授权安全修复与部署.md) 为准。客户端与服务端需同步升级，禁止使用本文旧的 HTTP 模型登记示例。

单文件 Go 服务：账号制授权、版本下发、模型加密授权、遥测上报、可配置惩罚规则、P10 网络黑洞指令。
零第三方依赖（只用标准库），`go build` 出来就是一个 exe。

```
server/
├─ main.go            启动、路由、限流、内置默认规则
├─ config.go          config.json、密钥生成（-init）
├─ crypto.go          HMAC 信封、PBKDF2、HKDF、AES-GCM、模型分块容器
├─ store.go           数据模型 + 单文件 JSON 存储（原子写）
├─ api_auth.go        登录 / 心跳 / 登出 / 改密
├─ api_versions.go    版本清单 / 切版本 / 下载（管理端上传发布）
├─ api_models.go      模型加密入库、授权、密钥下发、密文下载
├─ api_telemetry.go   遥测上报、P10 拉取与回执
├─ punish.go          P10 预设、端口派生、指令视图、释放
├─ rules.go           规则引擎（事件 → 阈值 → 动作）
├─ admin.go           后台会话、CSRF、页面渲染
└─ web/               后台页面与样式（黑金，与客户端一致）
```

## 1. 部署

```powershell
# 构建（本机已验证：Go 1.23.4 windows/amd64）
.\build.ps1                 # 或 build.cmd，产物 dist\server.exe

# 首次初始化：生成全部密钥与管理员口令
.\dist\server.exe -init -config dist\config.json
#   → 打印一次管理员口令，只此一次，记下来

# 启动
.\dist\server.exe -config dist\config.json
```

`config.json` 关键字段：

| 字段 | 默认 | 说明 |
|---|---|---|
| `listen` | `:8443` | 监听地址；建议前面挂 Caddy/Nginx 做 TLS |
| `public_host` | `43.142.96.150:8443` | 客户端看到的地址，也会进 P10 的豁免名单 |
| `tls_cert` / `tls_key` | 空 | 填了就直接自管 TLS，否则走反代 |
| `app_secret_k1` | 随机 | 客户端信封 HMAC（登录/心跳/遥测/版本/模型） |
| `app_secret_k3` | 随机 | P10 指令专用，泄露不连带授权密钥 |
| `model_master` | 随机 | 模型内容密钥的根，**丢了模型就解不开** |
| `sign_seed` / `sign_pub` | 随机 | Ed25519，版本清单签名；`sign_pub` 内置进客户端 |
| `admin_user` / `admin_pass` / `admin_salt` | `yg` / 哈希 | 后台账号，口令只存 PBKDF2 哈希 |

> `config.json` 是唯一密钥来源，权限 0600，别进 git、别进安装包。
> `data/` 里是业务数据（JSON）与 `builds/`、`models/` 二进制。

部署形态（`43.142.96.150`）：

```
43.142.96.150
├─ :8443        反代或自带 TLS  → server.exe
├─ :8080        仅内网/VPN      → 后台（或反代加 IP 白名单）
├─ data/store.json             业务数据
├─ data/builds/                已发布 exe
└─ data/models/                模型密文（.apom）
```

## 2. 后台怎么用

后台可用性更新：

- 概览展示在线账号数、在线会话数与最近心跳；“在线与会话”页面可按账号、完整机器码、登录地址、版本和连接状态查询。在线表示两个心跳周期内收到登录或心跳，且会话、账号授权有效，不保证客户端此刻仍在运行。
- 账号列表支持按账号、备注、设备机器码、设备地址、账号状态和在线状态筛选，展示绑定设备数量与上限；“踢下线”注销所选账号的全部有效会话，客户端下次复核时退出，用户可重新登录。
- 后台状态、套餐、通道和常见事件显示中文；所有后台时间统一为北京时间。未发生的时间显示“—”，有效期为零时显示“长期有效”。
- 指令记录页只按现有数据展示“等待回执”“已收到回执（效果未验证）”“已到期（恢复未确认）”等状态。可展开查看保存的配置、来源、创建人和解除登记信息；原始回执完整显示并进行 HTML 转义。创建记录、收到回执和实际效果是不同的证据，页面不再承诺五分钟内执行成功。
- 创建记录时会保存填写的原因。此前历史记录中未保存的原因不能补回，页面会明确提示。此次更新没有修改网络执行端、指令投递协议或驻留机制。

`https://43.142.96.150:8443/admin` → 管理员登录。所有写操作带 CSRF 与会话 Cookie（HttpOnly + SameSite=Strict）。

- **账号**：管理员建号，客户端没有任何注册入口。可设套餐/天数/设备上限/版本通道；支持冻结、封禁、延期、重置密码（自动踢线）、解绑设备、锁定版本。
- **版本下发**：选 exe + **手工填版本号** + 通道（stable/beta/archive）+ 是否强制 → 上传即发布。服务端算 SHA-256、用 Ed25519 签清单；客户端只按清单切版本，下架即不可选。
- **模型授权**：上传即分块加密入库（明文不落盘），按「模型 + 账号 + 机器码 + 到期时间」下发内容密钥；选择授权天数（1–3650），可吊销。
- **惩罚规则**：事件 + 阈值 + 窗口 + 动作。动作支持拉黑设备/踢线/冻结/降级/下发 P10/仅标记；带冷却、演练模式。默认已内置 5 条（调试器 2 次 → P3+P10、完整性失败 → 降级、注入 → 踢线+P10、虚拟机 → 观察、心跳异常 → 降级）。
- **P10 黑洞**：选预设（`net-hang` / `net-divert` / `net-rst` / `net-drip` / `net-empty` / `net-scope`）+ TTL → 下发。列表里能看到回执时间与落地面（`layer=l1+l2` / `divert_unavailable`），可随时释放。
- **遥测**：所有上报事件与命中的动作都留档，规则命中写审计。
- **审计**：谁在什么时候对谁做了什么，含 IP。

## 3. 客户端 API 契约

所有请求/响应都是同一个信封：

```json
{ "v":1, "ts":1761700000, "nonce":"b64-16B", "body":{ }, "sig":"hex64" }
```

`sig = HMAC-SHA256(secret, "v1.<ts>.<nonce>.<body 紧凑 json>")`；服务端校验 ±120s 与 nonce 重放。
客户端相关端点用 `k1`，P10 用 `k3`。**错误响应同样签名**，避免中间人伪造"你被封了"。

| 方法 | 路径 | 鉴权 | 说明 |
|---|---|---|---|
| POST | `/v1/auth/login` | 信封 k1 | `{username,password,hwid,hwid_parts,client_version,build}` → `{session,expires_in,lease,policy,versions,models,directives}` |
| POST | `/v1/auth/heartbeat` | `X-Session` + 信封 | 续期 + 权威复核（封禁/到期/吊销）+ 新指令 |
| POST | `/v1/auth/logout` | `X-Session` | 吊销会话 |
| POST | `/v1/auth/password` | `X-Session` | 改密（≥8 位） |
| POST | `/v1/version/manifest` | `X-Session` + 信封 | 可用版本列表（含 `selectable`/`reason`） |
| POST | `/v1/version/select` | `X-Session` + 信封 | `{version}` → 清单 + sha256 + Ed25519 签名 + 下载地址 |
| GET | `/v1/version/download?id=` | `X-Session` | 下载 exe，响应头带 `X-Build-SHA256` |
| POST | `/v1/model/list` | `X-Session` + 信封 | 模型与授权状态 |
| POST | `/v1/model/key` | `X-Session` + 信封 | `{model_id}` → 封装的 AES 内容密钥 + 到期时间 |
| GET | `/v1/model/blob?id=` | `X-Session` | 下载 `.apom` 密文包 |
| POST | `/v1/telemetry` | `X-Session` + 信封 | `{event,severity,bits,build}` → `{actions,directives}` |
| POST | `/v1/punish/pull` | `X-Session` | 拉 P10 指令（k3 签名） |
| POST | `/v1/punish/ack` | `X-Session` + 信封 k3 | 回执：落地层/端口/失败原因 |
| GET | `/healthz` | 无 | 存活 |

错误码：`AUTH_FAILED` `ACCOUNT_BANNED` `ACCOUNT_FROZEN` `ACCOUNT_EXPIRED` `DEVICE_LIMIT` `HWID_BANNED` `IP_BANNED` `SESSION_INVALID` `RATE_LIMIT` `VERSION_DENIED` `MODEL_NOT_LICENSED` `BAD_SIG` `REPLAY`。

账号不存在与密码错误统一返回 `AUTH_FAILED`（防枚举），密码校验恒定时间比较。

## 4. 安全设计要点

- **口令**：PBKDF2-HMAC-SHA256，31 万轮，16B 随机盐，逐用户。
- **会话**：不透明 ID 存服务端，900s 续期，单设备策略下异地登录顶掉旧会话。
- **设备绑定**：`username|hwid`，超上限返回 `DEVICE_LIMIT`；封禁按 hwid/ip/account 三种范围生效，心跳里做权威复核。
- **版本清单**：Ed25519 签名（私钥只在服务端），客户端内置公钥；改一个字节都验不过。
- **模型**：入库即 AES-256-GCM 分块加密，块 AAD 绑定 `model_id|块序号`，拼接/截断/换块都会失败；下发时内容密钥用 HKDF 按 `模型+机器码+授权ID+到期时间` 再包一层 —— 换个机器、改个到期时间都解不开。
- **限流**：登录 5 次突发 / 10 次每分钟；单账号 10 次/分；遥测按机器码限速。
- **后台**：Cookie 会话 + CSRF 双校验；口令只存哈希；建议只在内网/VPN 暴露后台路径。

## 5. 规则引擎

规则是纯服务端数据，客户端只上报事件：

```
事件(telemetry) ──► 匹配(Event / MinSeverity / Bits 前缀) ──► 计数(窗口内) ──► 冷却检查 ──► 动作
```

动作走的是和后台手工操作**同一套**函数（`createPunishment` / `Ban` / `Degrade` / 会话吊销），所以规则命中和人工操作在审计里长得一样，不会绕开留痕。

`dry_run` 只写审计不执行 —— 上线新规则前先用它跑一天看误伤。

内置事件名：`debug_detected` `vm_detected` `integrity_fail` `module_injected` `hwid_tamper` `vmp_unprotected` `beat_anomaly`，客户端可以用任意自定义事件名，规则里选 `*` 兜底。

## 6. 运维

- 备份：`data/store.json` + `data/models/` + `config.json`（`config.json` 丢了等于模型和签名全废）。
- 数据量：单实例 JSON 存储适合几千账号；日活上万切 PostgreSQL（`store.go` 是唯一改动点）。
- 日志：标准输出；审计在后台页面，也可直接读 `store.json`。
- 升级：替换 exe 即可，`store.json` 向后兼容（新增字段有零值默认）。

## 7. 已验证行为（`go test ./...`）

`ok apotheosis/server` —— 覆盖：建号登录/心跳/错密码、版本上传与切换、清单越权拒绝、模型加密入库（明文不入密文）、未授权取密钥被拒、授权后可取密钥、规则计数→封禁+下发 P10→心跳被踢、P10 下发与释放指令、后台 8 个页面渲染与 CSS、模型容器分块解密与 AAD 绑定、口令加盐哈希。
