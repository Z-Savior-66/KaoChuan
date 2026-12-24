# Janus 接入 Apotheosis —— 精确改动清单

> ## ⚠️ 2026-10-15 审计修正（**先读这一段**）
>
> 下面这份清单**不完整，而且有两处断言是错的**。审计（实机前、纯源码）发现的漏挂点：
>
> | 文档原文 | 实际情况 |
> |---|---|
> | §1.6「只要挂进 `otherDriver()`，两处分发就自动生效」 | **错。** `hotkey_blocking.cpp` 的 `update()` 里有一道 `const bool hardware = …` 白名单，**它在调用之前就短路**，JANUS 不进去就永远走不到 `maskPhysicalButton/maskPhysicalKey`（只会打印"当前设备/固件不支持"）。另外 `remoteKeyboard`（宏触发键拦截）和逐键屏蔽循环也是各自的白名单 |
> | §325「`HardwarePage` 没有按后端分支的字段逻辑，加进列表即可」 | **错。** `refreshStatus()` 按**下拉下标**判定设备名/连接状态/失败原因；`loadFieldsFromConfig()` 有 method→index 映射；`addItems` 与 `kInputMethodIds`、`m_deviceStack` 三者必须同序同下标。审计时 `addItems` 只有 9 项而 ids 有 10 项 → 配置成 JANUS 会落到 MAKCU 面板 |
> | 本清单只列了 7 个文件 | 实际还需要 `keyboard/keyboard_listener.cpp`（热键的**唯一读取入口**，缺了就是"按游戏机真鼠标不触发、按采集机鼠标反而触发"）、`qt_ui/config/config_bridge.cpp`（缺了就是"改了界面不生效 / 切方案互相污染"）、`runtime/aim_loop.cpp` 的 **`ensureMouse()`**（★ 最严重：缺了 JANUS 下瞄准链**根本没有驱动**，`MouseThread` 拿不到 pointer） |
>
> 上面这些**已经全部修好**（2026-10-15），并用两道机制钉住：
>   · `firmware-002/tests/check_wiring.sh` —— 文本级接线审计，**把调用注释掉就变红**（已实测）；
>   · `firmware-002/tests/janus_wiring_expr_test.cpp` —— 逐字复刻挂载处表达式的类型断言。
>
> ## ✅ 2026-10-15 补充：板子侧参数的界面入口已经补上
>
> 之前 `JanusDriver` 的 `setPassMode / setRate / setSmooth / setInjectTimeout /
> setKbdHold / setIdentityClone / saveConfig / panicNow` **全部零调用者** ——
> 也就是说：透传模式、上报率（8K）、细分、身份克隆这些能力**在界面上不存在**。
> 现在：
>   · 硬件页的 JANUS 面板多了整整一组"板子参数"控件 + 三个按钮（应用 / 存进板子 / 停火）；
>   · **连接时自动下发**（`applyJanusBoardSettingsOnConnect()`，两条连接路径都调），
>     可用 `janus_apply_on_connect` 关掉；
>   · 9 个新配置键按六处对齐落地，`firmware-002/tests/check_wiring.sh` 逐个钉住；
>   · 运行时回归 `[14]`：一组参数必须变成那六条命令，逐条核对载荷。
>
> 结论供后人参考：**"新增一个后端"在这套代码里从来不是"加一个分支"**，
> 而是"找齐所有按后端名分叉的白名单" —— 没找齐就是静默失效，编译器、单元测试、
> 静态分析都不会报。所以新增后端时请**先跑 `check_wiring.sh`**。

> **状态：✅ 已应用（2026-10-16）。此文件现在作为改动记录保留。**
>
> 实际改动见文末第 7 节。**仍未编译** —— 需要 Windows + MSVC + Qt6 + CUDA。
>
> **为什么没有直接改**：Apotheosis 的构建链是 MSVC + Qt6 + CUDA + TensorRT，
> 开发机上无法编译验证。而实际接入面比预期大得多（**15 处 / 7 个文件**），
> 任何一处手滑都会打断现有构建 —— 所以先把改动列清楚，由你审阅后再落地。
>
> **为什么不是"4 处小改动"**（我上一轮的估计错了）：
> `mouse_driver::open()` 在项目里**根本没有被调用**。真正的驱动构造链在
> `Apotheosis.cpp` 的 `createInputDevices()` 和 `reconnectMouseDevice()` 里直接 `new`。
> 另外轴屏蔽/按键屏蔽**不走 `IDriver`**，而是在 `hotkey_blocking.cpp` /
> `macro_engine.cpp` 里**按后端名字符串**分发。

---

## 0. 新增文件（已就位，无需改动）

```
Janus/host/janus/
├── janus_proto.h / .cpp       协议编解码
├── janus_transport.h / .cpp   平台传输（UDP / 串口）
└── janus_connection.h / .cpp  会话状态机
Apotheosis/src/mouse/
└── janus_driver.h / .cpp      IDriver 实现
```

**这 8 个文件是纯新增**，已经在开发机上通过语法检查
（`Janus/firmware/tests/check_janus_host.sh`，4/4 OK）。

---

## 1. 必须改（不改就跑不起来）

### 1.1 `CMakeLists.txt` —— 加入源码

在鼠标模块的显式列表里（现有 `"${SRC_DIR}/mouse/mouse.cpp"` 附近，约第 181 行）**追加 4 行**：

```cmake
    "${SRC_DIR}/mouse/janus_driver.cpp"
    "${SRC_DIR}/mouse/janus/janus_proto.cpp"
    "${SRC_DIR}/mouse/janus/janus_transport.cpp"
    "${SRC_DIR}/mouse/janus/janus_connection.cpp"
```

> ⚠️ 这个 CMake 用的是**显式源码列表**，不是 glob —— 不加就编不进去，
> 但也不会误伤别的文件（这点反而安全）。

### 1.2 `Apotheosis/src/Apotheosis.h` —— 全局声明

在现有 `extern std::shared_ptr<mouse_driver::IDriver> ferrumDriver;`（约第 32 行）附近**追加 3 行**：

```cpp
namespace mouse_driver { class JanusDriver; }
extern std::shared_ptr<mouse_driver::JanusDriver> janusDriver; // guarded by inputDeviceMutex
extern std::string janusLastError;
```

### 1.3 `Apotheosis/src/config/config.h` —— 配置字段

在设备配置字段区（`ferrum_port` / `cpbox_port` 附近，约第 335 行）**追加**：

```cpp
    // ── Janus（YD-WCHV4X7-KIT-002 自研固件） ──
    // 二选一：填 janus_ip 走网口；填 janus_port 走串口（两个都填时优先网口）
    std::string janus_ip = "192.168.7.2";
    int         janus_ip_port = 17890;
    std::string janus_port;             // 例如 "COM7"
    int         janus_baudrate = 6000000;
```

### 1.4 `Apotheosis/src/config/config.cpp` —— 读取（两处）

**（a）读取字段**：在 `ferrum_baudrate` / `cpbox_port` 的读取处（约第 489 行）后面追加：

```cpp
    janus_ip = get_string("", "janus_ip", janus_ip);
    janus_ip_port = std::clamp(static_cast<int>(get_long("", "janus_ip_port", janus_ip_port)), 1, 65535);
    janus_port = get_string("", "janus_port", janus_port);
    janus_baudrate = std::clamp(static_cast<int>(get_long("", "janus_baudrate", janus_baudrate)), 115200, 12500000);
```

> `get_string` 的具体函数名请照抄同文件里 `ferrum_port` 的读法 —— 各项目可能叫
> `get_string` / `getValue`，**以现有行为准**。

**（b）校验后端名**：第 468 行的 `input_method != "FERRUM" && ...` 那一串里**追加一个条件**：

```cpp
        input_method != "JANUS" &&
```

**（c）配置模板注释**：第 1350 行的后端列表**追加**：

```
# MAKCU | MAKCUNEW | KMBOXNET | FERRUM | DHZBOX_MINI | WINDOWS | CAT | CPBOX | JANUS
```

**（d）写回配置**（如果同文件有把字段写回 INI 的地方，约第 1363 行附近）追加：

```cpp
        << "janus_ip = " << janus_ip << "\n"
        << "janus_ip_port = " << janus_ip_port << "\n"
        << "janus_port = " << janus_port << "\n"
        << "janus_baudrate = " << janus_baudrate << "\n"
```

### 1.5 `Apotheosis/src/Apotheosis.cpp` —— 构造链（★ 两处！）

这个文件里**有两个**构造函数，都要加：

- `createInputDevices()` —— 第 **138 ~ 317** 行
- `reconnectMouseDevice()` —— 第 **318** 行起

**每一处要做 3 个动作：**

**(a) 声明 next 变量**（在 `nextFerrum` / `nextCat` 声明块里追加，约第 192 行与第 362 行）：

```cpp
    std::shared_ptr<mouse_driver::JanusDriver> nextJanus;
```

**(b) 构造分支**（在 `else if (cfg->input_method == "FERRUM")` 那一段后面追加，约第 290 行与第 400 行附近）：

```cpp
    else if (cfg->input_method == "JANUS")
    {
        // Janus 板：填了 IP 走网口，否则走串口。
        if (!cfg->janus_ip.empty())
        {
            nextJanus = mouse_driver::JanusDriver::openUdp(
                cfg->janus_ip, static_cast<unsigned>(cfg->janus_ip_port));
        }
        else
        {
            nextJanus = mouse_driver::JanusDriver::openSerial(
                cfg->janus_port, static_cast<unsigned>(cfg->janus_baudrate));
        }
        { std::lock_guard<std::mutex> lock(inputDeviceMutex); janusLastError = nextJanus->lastError(); }
        if (!nextJanus->isOpen()) nextJanus.reset();
    }
```

> 注意 `openUdp` / `openSerial` 返回 **unique_ptr**（和 Ferrum 的 `make_shared` 不同），
> 所以 `nextJanus` 用 `shared_ptr` 接：`nextJanus = JanusDriver::openUdp(...)` 会自动转换 ✓

`openSerial(port, baud)` 的 `baud` 是目标速率。工厂先用只读版本查询自动匹配当前速率，
不同值时发送 `SET_BAUD`，再打开目标速率并验证回复，成功后才创建驱动、订阅按键。
连接本身不保存 Flash；自动探测的档位范围见 `janus_serial.h/.cpp`。
目标还必须满足 `isSerialTargetBaudSupported` 的 CH346 分频约束；8M、12.5M 不能用作目标。
它们只保留为旧配置的只读探测候选。常用 6M；高速建议 10M，12M 接近 MCU 分频误差容限。

**(c) 赋值到全局**（在 `ferrumDriver = std::move(nextFerrum);` 那一块里追加）：

```cpp
        janusDriver = std::move(nextJanus);
```

**(d) 函数开头别忘了 `nextJanus.reset()`**（在 `oldFerrum.reset();` 那一组里）：

```cpp
    nextJanus.reset();
```

> 两个函数里的写法请**完全一致** —— 这两处不一致是这类改动最常见的翻车点。

**（e）全局对象定义**：在同文件（或全局定义处）照着 `ferrumDriver` 的定义加：

```cpp
std::shared_ptr<mouse_driver::JanusDriver> janusDriver;   // guarded by inputDeviceMutex
std::string janusLastError;
```

### 1.6 `Apotheosis/src/keyboard/hotkey_blocking.cpp` —— ★ 屏蔽功能的关键

**这是最容易漏、漏了症状最怪的一处**：轴屏蔽和按键屏蔽**不走 `IDriver`**，
而是按后端名分发。不加分支的话，Janus 的**轴屏蔽会静默失效**
（UI 上开关能点，但板子收不到命令）。

**(a)** 约第 40 行的 `otherDriver()` —— 加一个三元分支：

```cpp
std::shared_ptr<mouse_driver::IDriver> otherDriver(const std::string& backend) {
    return backend=="FERRUM" ? ferrumDriver : backend=="DHZBOX_MINI" ? dhzboxDriver :
        backend=="CAT" ? catDriver : backend=="CPBOX" ?
            std::static_pointer_cast<mouse_driver::IDriver>(cpboxDriver) :
        backend=="JANUS" ?
            std::static_pointer_cast<mouse_driver::IDriver>(janusDriver) : nullptr;
}
```

> 因为 **`JanusDriver` 自己实现了 `maskPhysicalAxis` / `maskPhysicalButton` /
> `maskPhysicalKey`**，所以只要挂进 `otherDriver()`，两处分发（`setButton` / `setAxis`）
> 就自动生效 —— **不需要改 `setButton()` 和 `setAxis()` 本体**。

**(b)** 文件顶部 include 区追加：

```cpp
#include "mouse/janus_driver.h"
```

### 1.7 `Apotheosis/src/macro/macro_engine.cpp` —— 宏输出

同文件里有 3 处按后端名取驱动（约第 132、290、292 行），都要加 Janus：

```cpp
    auto driver = backend=="FERRUM" ? ferrumDriver : backend=="DHZBOX_MINI" ? dhzboxDriver :
        backend=="CAT" ? catDriver : backend=="CPBOX" ? ... : backend=="JANUS" ? ... : nullptr;
```

顶部 include 同样加 `#include "mouse/janus_driver.h"`。

---

## 2. 建议改（不改也能跑，但体验/正确性打折）

### 2.1 `Apotheosis/src/runtime/aim_loop.cpp:1248` —— 自动停火的后端白名单

```cpp
            const bool methodOk = cfg.input_method == "MAKCU" ||
                                  cfg.input_method == "MAKCUNEW" ||
                                  cfg.input_method == "KMBOXNET" ||
                                  cfg.input_method == "FERRUM" ||
                                  cfg.input_method == "DHZBOX_MINI" ||
                                  cfg.input_method == "JANUS";      // ← 加这行
```

> 不加的话：**自动停火（trigger_auto_stop）对 Janus 不生效**。
> 这是个安全功能，建议加。

### 2.2 `Apotheosis/src/mouse/mouse.cpp:167` —— Ferrum 专用慢日志

那一段是 `strcmp(name,"FERRUM")==0` 的专用诊断，**Janus 不需要**。
如果想给 Janus 也加一条慢发日志，照抄那段并把名字换成 `JANUS`
（`directSend()` 对串口返回 false，所以这条日志对串口模式有意义）。

### 2.3 UI 后端下拉列表

如果 Qt UI 里有硬编码的后端列表，加上 `JANUS`。
（找不到也没关系 —— 直接改配置文件里的 `input_method = JANUS` 即可）

---

## 3. 落地顺序（建议）

1. 先做 **1.1 ~ 1.5**，把 `input_method = JANUS` 写进配置，**编译**
   —— 此时应该能连上板子、能移动、能点击（透传与注入的基本通路）
2. 再做 **1.6 / 1.7**，把屏蔽和宏接上
3. 最后做 **2.1**，把自动停火接上

**每步都能编译、都能单独验证**，出问题好定位。

---

## 4. 验证清单（接上板子后按顺序做）

| # | 检查 | 期望 |
|---|---|---|
| 1 | 配置 `input_method = JANUS`，`janus_ip = 192.168.7.2` | 启动日志出现 Janus 连接成功 |
| 2 | 看 `janusLastError` | 为空；非空说明订阅失败（热键会不可用） |
| 3 | 真鼠标插板子 Type-A，被控机侧 | 键鼠都能动（透传） |
| 4 | 程序发一条位移 | 被控机光标跟着动（注入） |
| 5 | 同时动真鼠标 + 发位移 | **两者叠加**（透传与注入合并正确） |
| 6 | 开"屏蔽 X 轴"，移动真鼠标 | **X 不动、注入照动** ← 验证 1.6 接对了 |
| 7 | 按瞄准热键 | 热键能触发 ← 验证 `ASYNC_BUTTON` 订阅生效 |
| 8 | 触发自动停火 | 能停 ← 验证 2.1 接对了 |

**第 6 步是判断 1.6 有没有接对的唯一可靠方式** —— 轴屏蔽是唯一"不走 IDriver"的能力。

---

## 5. 回退

改动都是**追加式**的（不改现有逻辑）。回退：

```bash
git checkout -- CMakeLists.txt Apotheosis/src/Apotheosis.h Apotheosis/src/Apotheosis.cpp \
                Apotheosis/src/config/config.h Apotheosis/src/config/config.cpp \
                Apotheosis/src/keyboard/hotkey_blocking.cpp Apotheosis/src/macro/macro_engine.cpp \
                Apotheosis/src/runtime/aim_loop.cpp
```

新增的 8 个文件删掉即可，不影响任何现有功能。

---

## 6. 已知未验证项（如实列出）

| 项 | 说明 |
|---|---|
| **未编译** | 本机是 macOS，Apotheosis 需要 MSVC+Qt6+CUDA。8 个新文件做过语法检查，但**改动后的现有文件没编译过** |
| **未实机** | 没有板子，协议只能靠"固件 C ↔ 主机 C++ 字节级一致"的测试保证（435 项） |
| **`get_string` 函数名** | 1.4(a) 里的配置读取函数名请照抄同文件现有写法 |
| **串口不需要 RTS/CTS** | PC 侧开不开都行：固件的 RTS/CTS 是 **MCU↔CH346C 的 UART 之间**，PC 到 CH346C 走 USB，由芯片内部处理 |
| **`janus_ip_port` 默认 17890** | 与 Apotheosis 的"局域网调参"端口同号。**不同设备上的同号端口不冲突**，但建议换个专用端口（改 `Janus/firmware/User/app_cfg.h` 的 `NET_PORT_DEFAULT` 与此处一致即可） |


---

## 7. 实际改动记录（已应用）

**共改 12 个文件：新增 87 行、就地修改 9 行、删除 0 行。**

| 文件 | 新增 | 修改 | 内容 |
|---|---|---|---|
| `CMakeLists.txt` | 5 | 0 | 4 个 Janus 源码加入显式列表 |
| `Apotheosis/src/Apotheosis.h` | 3 | 0 | `JanusDriver` 前置声明 + `janusDriver` / `janusLastError` |
| `Apotheosis/src/Apotheosis.cpp` | 31 | 0 | include + 全局定义 + **两个函数各一套**（声明/分支/赋值） |
| `Apotheosis/src/config/config.h` | 6 | 0 | `janus_ip` / `janus_ip_port` / `janus_port` / `janus_baudrate` |
| `Apotheosis/src/config/config.cpp` | 10 | 2 | 读字段、写回、模板注释；校验放行 JANUS |
| `Apotheosis/src/keyboard/hotkey_blocking.cpp` | 4 | 1 | include + `otherDriver()` 加 JANUS 分支 |
| `Apotheosis/src/macro/macro_engine.cpp` | 10 | 5 | include + 3 处分发 + 键盘分支 + inputError 白名单 |
| `Apotheosis/src/runtime/aim_loop.cpp` | 2 | 1 | 自动停火后端白名单 |
| `Apotheosis/src/mouse/mouse_driver.h` | 1 | 0 | `kBackendJanus` 声明 |
| `Apotheosis/src/mouse/mouse_driver.cpp` | 2 | 0 | `kBackendJanus` 定义 + 加入 `backendNames()` |
| `Apotheosis/qt_ui/pages/HardwarePage.cpp` | 1 | 0 | 下拉列表加 `"JANUS"` |
| `Apotheosis/qt_ui/config/ConfigManager.cpp` | 1 | 0 | `inputMethod()` 校验放行 `"JANUS"` |

### 已经做过的验证

| 项 | 结果 |
|---|---|
| 8 个新增 Janus 文件语法检查 | ✅ 4/4 OK（`tests/check_janus_host.sh`） |
| `JanusDriver` 完整实现 `IDriver` | ✅ `static_assert(!is_abstract_v<...>)` |
| 能力位三方一致 | ✅ `IDriver == janus_proto == 固件 == 0x1FF` |
| 协议字节级一致 | ✅ 435 项 |
| 连接层状态机 | ✅ 67 项（假传输） |
| 改动文件大括号平衡 | ✅ 全部平衡 |
| 后端计数一致性 | ✅ `JANUS` 与其它后端一样各 2 次 |
| `HardwarePage` 是否有按后端分支的字段逻辑 | ✅ **没有** —— 只读下拉值，加进列表即可，不会走空分支 |

### ⚠️ 仍**未**验证的

| 项 | 说明 |
|---|---|
| **未编译** | 本机无 MSVC/Qt6/CUDA。12 个改动文件里，改动的 9 行是就地修改（其余全是追加），已逐行 diff 核对，但**没有编译器确认** |
| **未实机** | 没有板子 |

### 回退

```bash
git checkout -- CMakeLists.txt Apotheosis/src/Apotheosis.h Apotheosis/src/Apotheosis.cpp \
                Apotheosis/src/config/config.h Apotheosis/src/config/config.cpp \
                Apotheosis/src/mouse/mouse_driver.h Apotheosis/src/mouse/mouse_driver.cpp \
                Apotheosis/src/keyboard/hotkey_blocking.cpp Apotheosis/src/macro/macro_engine.cpp \
                Apotheosis/src/runtime/aim_loop.cpp \
                Apotheosis/qt_ui/pages/HardwarePage.cpp Apotheosis/qt_ui/config/ConfigManager.cpp
```

```

---

## 追加：工作模式与新增命令（2026-10-15）

### 工作模式（`CMD_SET_MODE 0x4B`）

| 值 | 模式 | 描述符 | 输出节奏 | 键盘 |
|---|---|---|---|---|
| 0 | 性能（默认） | 端点重排 / 间隔改 8K / 序列号用板子自己的 / 缺键盘接口就补 | 8K（125µs） | 透传+注入都可用 |
| 1 | 透传 | **端点保真 / 间隔不动 / 序列号保真 / 不补键盘接口** | 跟随真设备 | 模板不带键盘接口时不可用 |

★ 两种模式都会让被控机**重新枚举**（约 20ms 断流）→ **只能在游戏外切换**。

### 诊断（只读查询）

| 命令 | 响应 | 内容 |
|---|---|---|
| `CMD_GET_API_VERSION 0x4C` | `0x87` | u16 api 版本 + u8 当前模式 |
| `CMD_GET_BUTTON_SRC 0x4D` | `0x88` | 按键 1..5 各 1 字节：0 没按 / 1 真实 / 2 注入 / 3 两者 |
| `CMD_QUERY_KEY 0x4E`（u8 hid） | `0x89` | 该键的来源（同上编码） |
| `CMD_GET_REJECTS 0x4F` | `0x8A` | u8 n + n×{cmd, reason, seq, 0}；reason：1 CRC / 2 未知命令 / 3 长度 / 4 越界 |

### 玩法型命令

| 命令 | 载荷 |
|---|---|
| `CMD_CLICK_SCHED 0x13` | u8 btn, u8 count, u16 hold_ms, u16 gap_ms |
| `CMD_TURBO 0x14` | u8 btn, u16 period_ms（0 = 关） |
| `CMD_SILENT_CLICK 0x15` | i16 dx, i16 dy, u8 btn, u16 hold_ms（移出→点击→移回） |
| `CMD_KEY_MULTI 0x24` | u8 n, u8 mod, u8 action（0 按 / 1 放 / 2 点）, u8 keys[n] |
| `CMD_MOUSE_RAW_FRAME 0x04` | u8 buttons, i16 x, i16 y, i8 wheel, i8 pan, i8 tilt（**共 8 字节**） |
| `CMD_MASK_AXIS 0x32` | u8 axis(0=X/1=Y/2=X+/3=X-/4=Y+/5=Y-), u8 on |

### 主机栈自愈（无需命令，板子自己做）

根设备 `ROOT_DEV_FAILED` 或"有设备在线却不再轮询"持续 **3 秒** → 重挂主机控制器 +
清状态表 + 重新枚举；**10 分钟内最多 3 次**，超限置故障码 `0xE6` 并停手。

### `CMD_MASK_AXIS 0x32` 轴向取值（两侧常量必须一致）

| axis | 0 | 1 | 2 | 3 | 4 | 5 | 8 | 9 | 10 |
|---|---|---|---|---|---|---|---|---|---|
| 含义 | X 整轴 | Y 整轴 | X+ | X- | Y+ | Y- | **滚轮整轴** | **W+** | **W-** |

★ 编号**向后兼容**：`0..5` 与最初发布完全一致，滚轮相关是**追加**的 `8/9/10`。
（曾经的"0/1/2 连续三根轴"方案已废弃 —— 那会让旧上位机的 `axis=2` 变成"屏蔽滚轮"。）
`6/7/11+` 未分配 → 固件记拒因、不改状态。

上位机侧对应 `janus::MaskAxis`。方向性屏蔽遵守 R2：**开关变化时清掉该方向已积压的真实输入**；
注入永不被屏蔽。
