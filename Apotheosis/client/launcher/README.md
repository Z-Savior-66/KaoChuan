# Apotheosis 启动器（客户端）

Win32 + GDI+ 的单文件启动器：登录 → 开屏动画 → 版本选择/切换 → 拉起主程序。
登录前不加载任何业务代码，主程序进程根本不存在，所以 dump 内存拿不到东西。

```
client/launcher/
├─ launcher.cpp     窗口、GDI+ 绘制、开屏动画、版本页、登录流程、反调试采集
├─ Api.cpp          信封签名/验签、登录、版本、下载校验、遥测、模型密钥
├─ Api.h
├─ Json.h           只读 JSON
├─ Vmp.h            VMProtect 标记（-WithVmp 时生效，否则空实现）
├─ api_test.cpp     网络层自检工具（不进发布包）
└─ build.ps1
```

## 构建

```powershell
cd Apotheosis\client\launcher
.\build.ps1                 # 普通构建 → build\ApotheosisLauncher.exe
.\build.ps1 -WithVmp        # 带 VMProtect 标记 → 再用 VMProtect_Con 过一遍
```

VMP 后处理（已验证可用，会打印 `VMProtectMarker "login"` / `"antidebug"`）：

```powershell
& "D:\Kaochuan\VMProtect3.9.4Ultimate激活版\VMProtect_Con.exe" `
    build\ApotheosisLauncher_vmp.exe build\ApotheosisLauncher_protected.exe
```

带 VMP 构建需要把 `VMProtectSDK64.dll` 一起放进发布目录（未加壳时不需要）。

## 配置 launcher.ini

和 exe 同目录：

```ini
server=https://43.142.96.150
insecure=0
build=launcher-1.0
```

- **没有 secret**：`app_secret_k1` 在构建时用 `-K1` 编进二进制（`/DAPOTH_K1`），配置文件里不再出现明文密钥。
  改密钥 = 用新 k1 重编客户端。
- `insecure=1` 只用于自签证书的内网调试。
- 主程序读同目录 `license.ini`（server / insecure / offline_grace）。

## 行为

| 阶段 | 动作 |
|---|---|
| 启动 | 读 ini；连不上就停在登录页并给出中性错误 |
| 登录 | `POST /v1/auth/login`，账号/密码/hwid；错误码映射成人话，不区分账号不存在与密码错 |
| 开屏 | 分层窗口，32ms 一帧，渐显 + 进度条 + 扫光弧，约 1.5s 后淡出 |
| 版本页 | 服务端下发 `selectable/reason`，客户端只渲染不判断 |
| 进入 | 本地已有该版本 → 直接拉起；没有 → 下载 + 校验 sha256 → 拉起 |
| 拉起 | `versions\<ver>\Apotheosis.exe --session <s_xxx>` |
| 遥测 | 启动时采集反调试特征位，命中就在登录成功后上报 `debug_detected` |

反调试特征位：`IsDebuggerPresent`、`CheckRemoteDebuggerPresent`、PEB、
`NtQueryInformationProcess(ProcessDebugPort/ProcessDebugFlags)`、硬件断点 Dr0–3、
rdtsc 时间差、CPUID hypervisor 位、VMP 自身的 `IsDebuggerPresent/IsVirtualMachinePresent/ImageCRC`。

## 未完成（下一轮）

- APOM 模型容器的客户端解密与缓存装载（密钥与密文下载链路已通，解密函数待接 TensorRT 加载路径）
- 登录前隐藏窗口类名/图标等指纹细节（当前类名 `ApotheosisLauncher` 可被枚举）


2026-10-31 调试器误报修订（用户本次明确授权）

原实现将单独的 ProcessDebugFlags/NoDebugInherit、计时波动、CPUID 虚拟化标志也按
三级告警处理。修订后仅明确的进程调试证据或完整性失败触发对应告警。
当前线程的 GetThreadContext 调试寄存器读取不再作为证据；VMP 运行时查询仅检查用户态调试器。
原始弱信号可保留在采样数据中，但单独出现时不发送 security telemetry。
服务器、证书指纹、密钥、协议与 VMP 项目没有更改。既有后台记录未修改。
