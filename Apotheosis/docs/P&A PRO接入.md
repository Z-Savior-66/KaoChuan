# P&A PRO（PNA）接入说明

> 状态：**代码已接入并编译通过，尚未做真机握手验证**（开发机上没有该设备）。
> 协议正确性用官方文档的帧示例做了单元测试，见文末「验证现状」。
>
> 补记（波特率）：原先 `open()` 是"按配置速率直接开串口"，**漏了官方的 `.baud(rate)`
> 切速握手**，所以只要选 115200 以外的档位（1M/8M 等）就必然收不到 `.version()`。
> 第 3 节第 4 条记录了现在实现的完整流程与失败口径。

## 1. 这是什么硬件

P&A PRO 串在电脑与 USB HID 外设之间做**透明透传**：电脑识别到的仍然是那台真实
鼠标/键盘/手柄，设备不改写外设身份，也不在 `passthrough` 模式下动输入。
需要软件接管时，才通过设备上**独立的一个控制串口**发命令。

- 控制通道在 Windows 上是一个 COM 口，**沁恒 CH347**，需要装官方驱动；
  设备管理器里没有新增端口时，先装驱动再重新插拔。
- 默认 `115200`，8 数据位 / 1 停止位 / 无校验 / 无流控。**DTR 与 RTS 必须为低电平**
  （与 Ferrum 后端正好相反，别照抄那边）。
- 公开的波特率只有六档：`115200 / 500000 / 1000000 / 2000000 / 4000000 / 8000000`。
- **选 115200 以外的档位不能"直接按那个速率开串口"**：设备上电一定在 `115200`，切速
  不跨重启保存，配置里的高速档只是**目标**，必须走官方的 `.baud(rate)` 握手切过去
  （见第 3 节第 4 条）。少了这一步，界面上选 1M/8M 就永远握手失败。
- 官网文档：<https://pnalink.cc/products/pa2/api>（注意站点用的是 `.html` 路径，
  导航里不带后缀的地址会回 404）。本仓库存档在 `docs/pnalink-pa2/`。

## 2. 两套命令面，和本驱动的取舍

官方同时公开两套：

| 格式 | 结构 | 特点 |
|---|---|---|
| P&A Native Command | `.cmd(args)` + `\r\n` | 可读；参数越界/能力不支持会回 `ERR ...` |
| Compact Binary Frame | `5A A5 <type> <len> <seq> <payload> <crc8>`，总长 6+len | 高频低开销；**设备不逐帧回错误** |

CRC 是 CRC-8/SMBUS：多项式 `0x07`、初值 `0x00`、RefIn/RefOut=false、XorOut=`0x00`，
覆盖 `type+len+seq+payload`，**不含**两个同步字节。

本驱动的取舍是：

- **只有位移走二进制帧**（`MOVE` 0x02，14 字节）。原因有两个：位移是瞄准热路径，
  需要最低开销；而且 `MOVE` 的 `dx/dy` 是**完整 i32**，文本与 `INPUT` 帧都给不了这个宽度
  （`INPUT` 的 `dx/dy` 只有 i16）。
- **其余全部走文本命令**。滚轮、按键、键盘、屏蔽都是低频动作，用文本能在设备失败时
  留下 `ERR ...`（错误类别/代码见官方文档）；二进制帧遇到不支持的分量是**静默忽略**的，
  排查时什么都看不到。

## 3. 四个必须遵守的协议约束

1. **控制前必须进 `debug_control`**。设备默认 `passthrough`，此时输入命令一律回
   `ERR app=-10`。所以 `open()` 里会先发 `.mode(1)` 并确认回 `debug_control`；
   拿不到就判定"打不开"，而不是"连上了却按不动"。
2. **成功保持静默**。控制类命令成功时设备**什么都不回**，没有 ACK 可等。因此驱动
   里 `send()` 的返回值只表示"整条命令完整写进了串口"，**不表示设备执行成功**。
   失败仍会回 `ERR`。需要确认实际效果只能在电脑端看。
3. **写失败/超时不代表设备没执行**。官方明确要求不要自动重发位移、滚轮、点击这类
   有累计效果的命令。本驱动不做任何自动重发。
4. **选 115200 以外的档位必须先切速**。设备上电恒定在 `115200`，`.baud(rate)` 的
   设置不跨设备重启保存。所以建链是两步：

   | 步 | 动作 | 依据 |
   |---|---|---|
   | ① | 按 **115200** 打开串口，`.version()` 过身份闸门 | 正常连接从默认 115200 开始 |
   | ② | 发 `.baud(目标)` → 等回执 `"<rate> switching"`（**在原速率上发出**）→ 等约 0.5 秒 → 主机侧 `SetCommState` 同步到新速率 → 用 `.version()` 完成一次**有效通信**确认 | 官方 `.baud()` 章节 |

   几个必须照做的细节：

   - 主机侧"能配到 8M"与"设备支持 8M"是两件事。驱动**先只验证主机侧**能不能配到
     目标速率（配不上就直接报错，连切速请求都不发），再下发 `.baud()`；否则设备会
     切到主机跟不上的档位，只能白等 15 秒自动回退。
   - 切速响应、以及切换完成后的第一轮确认，都在**旧的**速率上收发；确认阶段的
     乱码、残帧、`ERR` **都不算确认** —— 只有解析出合法的 `.version()` 才算。
   - 15 秒内没有成功通信，设备会自己回退到 `115200`。驱动在窗口内重试确认，但
     **不静默降级**：切不过去就判定"打不开"并给出具体原因（主机驱动不支持该速率 /
     设备回 `ERR baud_busy` / 切速后收不到有效响应）。用户选高速档是为了把物理回读
     的抖动压下去，悄悄按 115200 连上比连不上更难查。
   - 切换期间不发别的命令（`.info()` / `.status()` 挪到切速之后）。
   - 设备若还停在**上次会话**的高速档（上次异常退出、没还原），115200 上是没有回应的：
     驱动会用短超时先探 115200，探不到再用配置速率探一次，探到就直接用。

## 4. 接入点

新增：

| 文件 | 内容 |
|---|---|
| `Apotheosis/src/mouse/pna_protocol.h` | 纯协议层：CRC、成帧、payload 编码、文本命令拼装、响应解析。不碰串口/Windows，可单测 |
| `Apotheosis/src/mouse/pna_driver.h/.cpp` | 串口驱动：握手、轮询回读、注入、屏蔽、收尾 |
| `tests/pna_protocol_test.cpp` | 协议回归（含官方三个 CRC 帧向量） |

改动（后端路由，与本项目其他后端同样的位置）：

- `Apotheosis/src/mouse/mouse_driver.h/.cpp` — `kBackendPna = "PNA"`、`backendNames()`、`open()` 分支
- `Apotheosis/src/config/config.h/.cpp` — `pna_port` / `pna_baudrate`，`input_method` 白名单，dump
- `Apotheosis/src/Apotheosis.cpp` — `pnaDriver` / `pnaLastError` 全局、创建/重连/退出释放
- `Apotheosis/src/runtime/aim_loop.cpp` — 驱动选择链、自动急停的 `methodOk` 白名单
- `Apotheosis/src/macro/macro_engine.cpp` — 键盘注入路径、驱动选择、失败诊断
- `Apotheosis/src/keyboard/hotkey_blocking.cpp` — 逐键屏蔽、物理回读、状态文案
- `Apotheosis/src/keyboard/keyboard_listener.cpp` — 物理按键/键盘回读
- `Apotheosis/qt_ui/pages/HardwarePage.cpp/.h`、`Apotheosis/qt_ui/config/ConfigManager.*`、`Apotheosis/qt_ui/config/config_bridge.cpp` — 界面下拉、端口/波特率、状态卡
- `CMakeLists.txt`、`tests/CMakeLists.txt`

## 5. 能力与取舍

能力位如实上报**全部**：位移 / 左中右+侧键 / 滚轮 / 键盘 / 真实键盘屏蔽 / 物理回读。

### 物理回读是轮询的

与 Ferrum 那类会主动上报按键状态的固件不同，P&A PRO **不会主动上报物理输入**，
只能查询：`.btns()`（5 位鼠标按键掩码）与 `.keys()`（物理键盘快照）。
所以驱动自带一个轮询线程，把结果搬进缓存，让 `physicalButtonPressed()` /
`physicalKeyPressed()` 对调用方仍然是非阻塞的。

**代价必须说清楚**：这些查询与位移共用同一条串口链路，而写入是串行化的。

| 查询 | 频率 | 115200 下约占链路 |
|---|---|---|
| `.btns()` | 每 8ms（125Hz） | 发 9 字节 + 收 3~4 字节 ≈ 1.1ms/次 |
| `.keys()` | 每 32ms（约 31Hz） | 响应行约 50 字节 ≈ 4.5ms/次 |

合计约 1/4 的链路时间。查询写入期间瞄准线程想发的位移帧要排队，这是拿**物理回读可用**
换来的延迟抖动。**想让回读更细、抖动更小就把波特率调上去**（1M 以上基本可忽略）。

### `.keys()` 的投影是残缺的

`.keys()` 只回**前 6 个 keycode 的兼容投影**，modifier 只体现在 `mods` 位图里。
`rollover=1` 表示设备报了 error usage 或物理状态超出六项容量 —— 此时投影是残缺的。

因此 `physicalKeyPressed()` 在「快照没拿到」或「rollover」时返回 **-1（未知）**，
**不会**乐观地回 0 说"这个键没按下"。拿未知当"没按下"是这类回读最容易出的错。

### 键盘 tap 用主机侧定时

没用官方的异步 `.press(key, hold_ms)`：它在设备侧**只有一个释放定时器**，换键会先把
旧键放掉，并发 tap 会互相打架。驱动改成主机侧 `down` → sleep → `up`，语义确定，
与 Ferrum / KMBoxNet 两个后端一致。调用方由 `directSend() == false` 负责不在瞄准
线程上调它。

### 收尾与安全

- **析构时收回自己下发的每一个屏蔽**（轴/按键/键盘键）。屏蔽是设备侧的持久状态，
  不管就等于给用户留一个"某个键永远按不出来"的坑。
- 析构按官方建议顺序收尾：`.buttons(0)` → `.kbd_init()` → `.unlock_all()` → `.mode(0)`；
  最后一步把设备交还默认的透明透传。
- 进控制模式时挂一次 `.release(300000)`（设备侧超时释放），轮询线程每 60 秒续期。
  程序崩了没人续期，设备最多 5 分钟后自己清干净所有注入状态 —— 这是"别把键卡住"的
  最后一道保险。
- 写失败时执行结果未知，屏蔽类操作按**已屏蔽**记账并标记 uncertain，交给收尾流程统一解除。

### 屏蔽记账自己加了一层锁

`ownedButtonMasks_` / `ownedAxisMasks_` / `ownedKeyMasks_` / `movementKeysMasked_`
会被两条**持不同锁**的路径并发写：

- `hotkey_blocking` 的逐键屏蔽 —— 持 `inputDeviceMutex`
- 自动急停的 `maskRealKeyboard()` —— 经 `MouseThread`，持的是 `input_method_mutex`

两把锁不是同一把，所以驱动内部另加了 `maskMutex_` 把这几张普通数组串起来。
（照抄 KMBoxNet 那种写法会留下撕裂读/丢更新：那两处调用在 KMBoxNet 上并不重叠，
在这里却会。）`maskRealKeyboard` 与三个 `maskPhysical*` 因此拆成"已加锁"的内部实现，
而不是层层嵌套调用 —— 否则同一把非递归锁会自死锁。

### 界面状态显示固件版本

连接成功时界面状态卡会显示固件版本（`.version()` 的原始响应，如 `v1.0`）。这是
**身份闸门**的结果：能读到版本就说明控制通道确实按 P&A 协议应答了，而不是
"串口打开了但对面是别的东西"。失败时状态卡直接给出具体原因。

### 自动急停

`maskRealKeyboard()` 走 `.disable(key,1)` 逐键屏蔽，冻结 A/D/S/W（keycode 4/7/22/26）
的**物理**输入，让角色凭游戏自身停止行为滑停，而不是注入反向键刹车。
`keyboardMaskExpires()` 返回 `false`：屏蔽是设备侧持久状态，**不会自己过期**，
必须由调用方显式发 `maskRealKeyboard(0)` 解除（与 KMBoxNet 后端同款语义）。

## 6. 配置

```ini
# Hardware / input device
input_method = PNA
pna_port = COM7
pna_baudrate = 115200
```

界面入口：**硬件页 → 输入方式 → `P&A PRO（PNA）`**，下方填串口与波特率。
波特率下拉是 PNA 专属的六档（与通用的 `kBaudPresets` 不同 —— 后者里的
921600 / 1500000 / 3000000 / 6000000 **设备一个都不支持**）。

`pna_baudrate` 是**目标速率**，不是"打开串口时用的速率"：驱动一律先按 115200 建链，
再按 `.baud(rate)` 握手套用到这里选的值。若被手改成档位外的值，加载时会收敛到最近的
合法档并把有效值写回 ini，免得连上之后每条命令都失败。

连接成功后状态卡显示的是**实际生效的链路速率**（`.baud()` 握手的结果），不是配置值 ——
"选了 8M 到底切没切上去"只能从那里看。速率切换失败时状态卡直接给出原因（主机驱动不
接受该速率 / 设备回 `ERR` / 切速后收不到有效响应），不会静默按 115200 连上。

## 7. 验证现状

> ⚠ 本次改动所在的工作副本里**没有 `tests/` 目录**（下面"上一轮记录"里的几个用例来自
> 另一份工作副本，本轮无法重跑）。所以本轮改用"单独编译受影响的 TU + 协议层自测"来验证。

**本轮（补波特率切换）已验证：**

- `pna_protocol.h` 新增的 `.baud()` / `.baud(rate)` 拼装与回执解析用一份独立自测逐条
  钉住（`build/pna-check/baud_parse_test.cpp`，全部断言通过）：查询回 `115200`、切速回
  `1000000 switching`、六档都能解析、容忍前导空格；而 `ERR baud_busy`、
  `ERR baud_unsupported`、空行、`switching`（没有数字）、`921600`（档位外）、
  `1000000switching`（缺空格）、`1000000 switching extra`（尾巴有杂质）、`v1.0`、
  溢出值 —— 全部必须判为**解析失败**（宁可当失败，也不能拿一个可疑值去改主机速率）。
- **按工程真实编译参数**（`build/cache`，用 `tools/build.ps1` 的参数配出来的 Ninja 树，
  `/utf-8 /Zc:char8_t- /W3 /sdl`）单独编译了受影响的 4 个 TU，**无 error**：
  `pna_driver.cpp.obj`、`HardwarePage.cpp.obj`、`mouse_driver.cpp.obj`、`Apotheosis.cpp.obj`。
- **完整构建 + 链接已跑通**：在 `build/cache`（Ninja，参数与 `tools/build.ps1` 一致，
  未启用美乐威 SDK）下 `cmake --build build/cache --config Release --target Apotheosis`
  **全部成功**，产出 `build/Apotheosis/Apotheosis.exe`（Qt 部署与 CUDA/TensorRT 运行时
  DLL 都已随构建拷进同目录）。在该 exe 里逐字节检索到 `.baud(` / `.baud()` /
  `switching` / `bps`，确认切速代码确实被链了进去。

**真机待验证（波特率部分）：**

- 选 `1000000` 连接：状态卡应显示"链路 1000000"，日志里应出现
  `[PNA] 链路速率 1000000 bps(.baud() 确认)`（`未确认` 表示设备没按协议回答这条查询，
  连接仍然可用）。
- 选 `8000000` 连接：能连上说明主机侧驱动与设备都吃 8M。连不上时状态卡的措辞会区分
  **主机侧**（`主机串口驱动不接受 8000000 bps (错误码 …)`）与**设备侧**
  （`设备拒绝了速率切换 … ERR baud_busy/baud_unsupported` / `切速后收不到有效响应`）——
  这两类问题的排查方向完全不同。
- 切换期间让官方升级工具（或第二个程序）抢占同一只串口：应看到 `ERR baud_busy`。
- 用 1M 连上后拔插设备再连：115200 首探应立刻成功并重新切速（切速不跨重启保存）。
- 用 1M 连上后**强制结束进程**（不触发收尾），再启动：115200 首探失败后应改用 1M 探通。

**上一轮记录（本工作副本已无 `tests/`，本轮未重跑）：**

- `tests/pna_protocol_test.cpp` —— **逐字节比对官方文档给出的三个 CRC 帧示例**：
  `.mode(1)` → `5A A5 11 01 07 01 76`；`INPUT` 帧 → `5A A5 01 07 2A 64 00 CE FF 00 00 00 9D`；
  查询版本 → `5A A5 0A 01 08 00 5F`。这三条同时覆盖 CRC 参数、字段顺序与长度口径。
  另覆盖：帧长度口径与 payload 上限、i32 边界（含 `INT32_MIN/MAX`）、小端读写、
  文本命令格式、修饰键展开、裸值/错误响应、`key=value` 解析、`.keys()` 快照解析
  （含 rollover 与缺 `valid` 字段必须判为不可用）。
- `tests/mouse_driver_test.cpp` —— `backendNames()` 含 PNA；工厂对 PNA 未填串口时
  拒绝并给出理由（不静默回落）；`PnaDriver` 未打开时的全部契约（能力位、未知回读为
  -1、`keyboardMaskExpires()==false`、`directSend()==false`），且不支持的波特率在
  **打开端口之前**就被挡掉（所以这个用例不会去碰真机上的任何端口）。
- `tests/input_method_config_test.cpp` —— PNA 的配置项能活过一次 `load`
  （白名单漏了 PNA 就会被静默改回 MAKCU）。
- **主程序编译**：当时那棵树里改动过的每个 TU 都重新编译通过
  （`pna_driver.obj`、`mouse_driver.obj`、`config.obj`、`aim_loop.obj`、
  `macro_engine.obj`、`hotkey_blocking.obj`、`keyboard_listener.obj`、
  `Apotheosis.obj`、`HardwarePage.obj`），无 error。

**上一轮没能验证的（本轮已在新建的 `build/cache` 里跑通链接，这段留着说明历史原因）**：
当时那棵构建树里主程序 `ai` 目标的**链接**失败，原因是既有环境问题，与改动无关 ——

> `build/cuda/CMakeCache.txt` 里的 `MAGEWELL_SDK_ROOT` 指向
> `build/diag/mw_sdk_installed`，而 `build/` 被 gitignore、`build/diag` 已被清理，
> 该目录不存在了。于是链接报 `LNK1181: 无法打开输入文件 .../LibMWCapture.lib`。
> 只要 `magewell_capture.cpp` 需要重新编译（改 `config.h` 就会连带触发），
> 这棵树就无法完成链接，**在我改动之前就是这样**。

`docs/采集卡官方SDK适配.md` 写明"未设置 `MAGEWELL_SDK_ROOT` 时程序仍可构建
（设备列表不提供美乐威 SDK 入口）"。为了不动用户的构建目录，我在**新目录**
`build/pna-verify` 上带 `-DMAGEWELL_SDK_ROOT=""` 做了一次完整验证构建：
**编译 + 链接全部成功**，产出 `build/pna-verify/Release/Apotheosis.exe`。
在该产物里逐字节检索，`.btns()` / `.keys()` / `.unlock_all()` / `.kbd_init()` /
`.disable(` / `.lock_mx(` / `.mode(1)` 都在 —— 驱动确实被链了进去。

> 注意 `build/pna-verify` 是自己新开的验证树（约 5.5 GB），`build/` 已被 gitignore，
> 不需要时直接删掉即可。要恢复带美乐威 SDK 的构建，按上面那份文档重新
> `cmake -S . -B build/cuda -DMAGEWELL_SDK_ROOT=".../MagewellSDK"`。

`tests/config_migration_test.cpp` 也跑过（0 项失败）：新增的 `pna_port` / `pna_baudrate`
不影响既有配置的加载/迁移/保存往返。

**顺带修掉的既有问题**：`tests/mouse_driver_test.cpp` 在 CPBOX 加入后就**链接失败**
（源文件列表漏了 `cpbox_driver.cpp`），而且断言还停在"六种后端"。已补齐源文件与期望值。

待真机验证（**建议按这个顺序**）：

1. 装 CH347 驱动，确认设备管理器出现新的 COM 口。
2. 硬件页选 `P&A PRO（PNA）`、填串口，点连接。状态卡应显示"已连接"；失败时
   状态卡会直接给出具体原因（未填串口 / 不支持的波特率 / 收不到 `.version()` /
   进不了 `debug_control`）。
3. **波特率**：先按默认 115200 连一次；再改成 `1000000` 连一次（状态卡应显示
   "链路 1000000"）；最后试 `8000000`（主机驱动或设备任一侧吃不下时，状态卡会指出是
   哪一侧）。
4. 鼠标位移、五键、滚轮各试一次（此时设备应已进 `debug_control`）。
5. 物理按键回读：**用真鼠标按左键**，看热键/触发有没有反应 —— 这条验证的是轮询回读。
6. 键盘注入与逐键屏蔽（`.down/.up`、`.disable`）。
7. 自动急停：触发时确认按住的移动键被冻结，松开后恢复。
8. 退出程序后确认设备回到 `passthrough`（透明透传仍正常）。

## 8. 已知边界

- **本轮没有真机验证**。协议按官方文档实现并用文档的 CRC 向量钉住，但"文档实现"
  与"真机行为"之间仍有差距，尤其是：
  - `.version()` 的响应格式（驱动放宽到"`v`/`V` 开头或纯数字"，比文档示例宽）；
  - `.keys()` 的 `keys=[]` 是否恒为 6 项（驱动容忍更少项，多余的忽略）；
  - 回读轮询与位移共链路的实际抖动（上面给的是按字节数算的估算，不是实测）；
  - `.baud(rate)` 的"约 0.5 秒生效"真机是多少：驱动固定等 600 ms 再改主机速率，
    之后还有 3 轮（每轮 400 ms + 150 ms）确认。如果实测发现某档偏慢，改
    `kBaudSwitchSettleMs` / `kBaudConfirmRounds` 即可，两处都在 `pna_driver.cpp` 顶部。
  - **8M 的可达性取决于主机侧驱动**：Windows 的 USB 串口驱动可能直接拒绝 `8000000`，
    也可能"接受但悄悄取整"。前者由驱动在**下发切速请求之前**就报出来（不会去动设备），
    后者表现为"切速后收不到有效响应"，那时换 4M/2M/1M 更实际。
- **退出时不还原速率**（当前取舍）：设备会停在本次会话的速率上，直到再次切换或重启。
  下次启动由"115200 首探失败 → 用配置速率再探"这条路径兜住，不会因为停在高速档就连
  不上；但**要用官方升级工具时得先自己切回 115200**（或拔插一次设备）。
  要做"退出自动还原 115200"是独立一小步：析构里在 `.mode(0)` 之后发
  `.baud(115200)` 并等回执，代价是退出多约 0.6~1 秒。
- 手柄控制（`.gp_*` / `.gbtn()`）**没有接入**：`IDriver` 里没有手柄接口，
  本项目的输入链路也没有手柄输出需求。
- `.gbtns()` 回的是 32 位**无符号**掩码（官方示例 `2147483653`），超出 `int`。
  协议层的 `parseBareInt()` 是 int 域，会拒掉这个值 —— 这是**有意**的（不能悄悄放宽
  把越界吃掉）。将来要接手柄得另写 u32 解析器，`pna_protocol.h` 里有注释标注。
- 未登记到 `docs/需求与更新登记表.md`：那张表要求**版本号 + 提交哈希**，本轮没有提交
  （工作副本里也没有 git），填入就是编造。提交后按模板补一行即可（类型=新增/修复，
  模块=设备，变化=支持 P&A PRO 串口接入并按 `.baud()` 握手切换波特率，
  用户要做=输入方式选 PNA 并填串口与波特率）。
