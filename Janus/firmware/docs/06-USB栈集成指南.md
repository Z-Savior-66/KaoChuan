# USB 栈集成指南（★ 动手前必读）

> 本文解决一个**实测确认过的硬障碍**：WCH 官方的设备栈与主机栈**无法按原样同时使用**。
> 不处理的话表现是"一个 USB 口正常、另一个口完全没反应"，且编译期报错会指向误导性的位置。

---

## 1. 问题：两个栈用同名宏指向不同控制器

CH32V407 有两组独立 USB 2.0 高速控制器：

| 控制器 | 引脚 | 本板用途 |
|---|---|---|
| **USBHS1** | **PA11/PA12** | **Device** → 板上 USB1 Type-C → **被控机** |
| **USBHS2** | **PB6/PB7** | **Host** → 板上 USB2 → CH334P HUB → 双 Type-A → **真键鼠** |

**本项目两组必须同时工作。** 但官方两套栈各带一份控制器选择块，且宏名冲突：

```
设备栈 ch32v407_usbhs_device.h         主机栈 ch32v407_usbhs_host.h / app_km.h
─────────────────────────────────────  ────────────────────────────────────────
#ifndef USBHS_CONTROLLER               #ifndef USBHS_CONTROLLER
#define USBHSD       USBHS1D/2D        #define USBHSH       USBHS1H/2H
#define RCC_HBPeriph_USBHS  ←────同名────→ #define RCC_HBPeriph_USBHS
#define RCC_UTMIcmd(x)      ←────同名────→ #define RCC_UTMIcmd(x)
#define USBHS_IRQn / IRQHandler        #endif
#define USBHS_EXTI_Line
#define USBHSD_UEP_*_BASE
#endif
```

**两个后果：**

1. **守卫冲突**：两块都是 `#ifndef USBHS_CONTROLLER`。先被包含的那个把控制器选好，
   后一个整块被跳过 —— **另一个栈的 `USBHSD` / `USBHSH` 从未定义，编译直接失败**，
   而报错会指向栈内部一堆不相干的文件。
2. **宏值冲突**：即便绕过守卫，`RCC_HBPeriph_USBHS` 与 `RCC_UTMIcmd` 是**同一个宏名却要
   指向两个不同控制器**。必有一个栈拿到错的时钟使能与 UTMI 控制 ——
   运行时症状是**一个口能枚举、另一个口毫无反应**，这种问题极难定位。

---

## 2. 官方自己怎么解的

官方例程 **`EVT/EXAM/USBHS/Device_Host/Device_Host_DataTrans/`** 就是"设备 + 主机同时用"。
它的做法（已逐行核对）：

| 官方做法 | 证据 |
|---|---|
| 把控制器选择块**集中到一个头文件** | `User/device_host_trans.h` |
| **把设备头里那份选择块删掉** | 该例程的 `USB_Device/ch32v407_usbhs_device.h` **没有** `#ifndef USBHS_CONTROLLER` 块，只剩 UEP 宏与 API |
| **主机栈改用不冲突的名字** | `USB_Host/ch32v407_usbhs_host.c` 里用的是 `RCC_HBPeriph_USBHSH` 和 `RCC_Host_UTMIcmd` |

**本项目的配对与官方相反**，因为接线不同：

| | 官方那块板的默认 | **YD-WCHV4X7-KIT-002** |
|---|---|---|
| Host | USBHS1 | **USBHS2** |
| Device | USBHS2 | **USBHS1** |
| 对应官方宏分支 | `USBHS_CONTROLLER_1` | **`USBHS_CONTROLLER_2`** |

---

## 3. 解决方案：三步

### 第 1 步：加入 `User/usb_hs_select.h`（已完成）

本仓库已提供。它把**两块选择块合并成一份**，同时定义两套栈需要的名字：

```c
USBHS_CONTROLLER = USBHS_CONTROLLER_2

/* 设备端 = USBHS1 */
#define USBHSD                USBHS1D
#define USBHS_IRQn            USBHS1_IRQn
#define USBHS_IRQHandler      USBHS1_IRQHandler
#define USBHS_EXTI_Line       EXTI_Line18
#define RCC_HBPeriph_USBHS    RCC_HBPeriph_USBHS1      ← 设备栈要的通用名
#define RCC_UTMIcmd(x)        RCC_UTMI1cmd(x)
#define USBHSD_UEP_*_BASE     0x400240xx

/* 主机端 = USBHS2 */
#define USBHSH                USBHS2H
#define RCC_HBPeriph_USBHSH   RCC_HBPeriph_USBHS2      ← 主机栈要的新名
#define RCC_Host_UTMIcmd(x)   RCC_UTMI2cmd(x)
#define EXTI_HOST             EXTI_Line20
```

要**最先**被包含。本项目已在 `User/app_cfg.h` 顶部加好：

```c
#include "ch32v4x7.h"
#include "debug.h"
#include "usb_hs_select.h"   /* ★ 必须早于任何 USB 栈头文件 */
```

> 也可以在 `ch32v4x7_conf.h` 顶部加同一行，效果等价。**两处只加一处**，避免重复。

### 第 2 步：删掉官方设备头里的选择块

编辑拷进工程的 `usb/ch32v407_usbhs_device.h`，**整块删除**：

```c
/* ↓↓↓ 这一段整块删掉（从 #ifndef 到对应的 #endif） ↓↓↓ */
#ifndef USBHS_CONTROLLER
#define USBHS_CONTROLLER_1      1
#define USBHS_CONTROLLER_2      2
#define USBHS_CONTROLLER        USBHS_CONTROLLER_1
#if (USBHS_CONTROLLER == USBHS_CONTROLLER_1)
...
#endif
#if (USBHS_CONTROLLER == USBHS_CONTROLLER_2)
...
#endif
#endif
/* ↑↑↑ 删到这里 ↑↑↑ */
```

**保留下面的**：`USBHSD_UEP_TX_EN` / `USBHSD_UEP_TXCTRL` / `USBHSD_UEP_TXBUF` /
`USBHSD_UEP_TLEN` 等端点宏，以及全部 `extern` 声明。

> 这些端点宏用的是 `USBHSD_UEP_TXCTL_BASE` 之类的基址，由 `usb_hs_select.h` 提供 —— 删掉
> 选择块不会破坏它们。

### 第 2.5 步：★ 后两步补丁（实测发现，不能漏）

**补丁 4：vendor 的 .c 必须能看到选择头的定义**

`ch32v407_usbhs_host.c` / `ch32v407_usbhs_device.c` 自己不包含
`usb_hs_select.h`，所以看不到 `RCC_HBPeriph_USBHSH`、`USBHSD` 等。
在**两个 .c 的开头**各加两行：

```c
#include "usb_hs_select.h"    /* 双控制器选择 */
#include "usb_stack_app.h"    /* app 层符号声明 */
```

**补丁 5：去掉对官方 demo 应用层的依赖**

`ch32v407_usbhs_device.c` 里有 `#include "usbd_composite_km.h"`，
而那个头属于官方 demo（"用物理按键模拟键鼠"的玩具），本工程不用。
它只为 **2 个符号**：

| 符号 | 本工程由谁提供 |
|---|---|
| `KB_LED_Cur_Status` | `User/dev_hid.c`（被控机下发的键盘 LED 状态） |
| `MCU_Sleep_Wakeup_Operate()` | `User/dev_hid.c`（空实现 —— 本设备不进低功耗，睡眠会带来不可预测的唤醒延迟） |

所以直接把这行 include 删掉即可，两个符号由 `usb_stack_app.h` 声明、
`dev_hid.c` 实现。

> **这条也说明了一件事**：vendor 的设备栈对应用层的耦合**只有 2 个符号**，
> 这是能把它直接拿来用的前提。若耦合很重，就得自己写设备栈了。

### 第 3 步：改主机栈里的 2 个宏名

在**拷进工程的主机栈**里改：

| 文件 | 原 | 改为 |
|---|---|---|
| `usb/ch32v407_usbhs_host.c` | `RCC_HBPeriph_USBHS` | `RCC_HBPeriph_USBHSH` |
| `usb/ch32v407_usbhs_host.c` | `RCC_UTMIcmd` | `RCC_Host_UTMIcmd` |
| `usb/ch32v407_usbhs_host.h` 的同名选择块 | — | **整块删除**（同第 2 步） |
| `usb/app_km.h` 的同名选择块 | — | **整块删除**（它抄了一份，必须一起删） |

用 `sed` 一次改完：

```bash
cd <工程>/usb
sed -i 's/RCC_HBPeriph_USBHS\b/RCC_HBPeriph_USBHSH/g; s/\bRCC_UTMIcmd\b/RCC_Host_UTMIcmd/g' \
    ch32v407_usbhs_host.c
```

---

### 第 2.6 步：★★ 补丁 6 / 7 —— 描述符与回调的接线（2026-10-15 审计后新增）

这两步不是"让代码编得过"，而是**让功能真的连上**。它们对应审计里最严重的两个发现：
clone 明明做了却完全没效果（描述符没换）、透传明明写了却没有数据来源（回调没人调）。

**补丁 6：设备栈的描述符一律走本工程 getter（9 处）**

| 原来 | 改成 |
|---|---|
| `pUSBHS_Descr = MyDevDescr;` | `dev_hid_dev_desc()` |
| `pUSBHS_Descr = MyCfgDescr; len = DEF_USBD_CONFIG_DESC_LEN;` | `dev_hid_cfg_desc(&len)`（长度也要用实际值） |
| `&MyCfgDescr[18]` / `&MyCfgDescr[43]`（HID 描述符） | `dev_hid_hid_desc(2u/1u, &len)` —— **按接口协议号在生效的配置描述符里找**，不写死偏移 |
| `KeyRepDesc` / `MouseRepDesc` | `dev_hid_report_desc(2u/1u, &len)` |
| `MyLangDescr/MyManuInfo/MyProdInfo/MySerNumInfo` | `dev_hid_string_desc(0/1/2/3, &len)` |
| `MyCfgDescr[7] & 0x20`（远端唤醒判定） | `dev_hid_cfg_desc(0)[7] & 0x20` |

**补丁 7：主机栈把真设备的描述符与报表交给本固件（6 处，全在 `app_km.c`）**

| 位置（官方 HOST_KM 例程） | 调用 |
|---|---|
| `USBH_GetDeviceDescr` 成功之后 | `host_hid_on_device_desc(DevDesc_Buf, 18)` |
| `USBH_GetConfigDescr` 成功之后 | `host_hid_on_config_desc(Com_Buf, len)` |
| `HID_GetHidDesr` 成功之后 | `host_hid_on_report_desc(是否键盘, Com_Buf, HidDescLen)` |
| 四处 `USBH_GetStrDescr` 成功之后（各 2 份：HID 与非 HID 两条枚举路径） | `host_hid_on_string_desc(真设备的索引, Com_Buf, Com_Buf[0])` ← 克隆的字符串层。**必须按真设备描述符里写的索引存**（iManufacturer/iProduct/iSerialNumber 可能不是 1/2/3），否则克隆的字符串永远查不到 |
| `USBH_GetHidData` 调用**之前** | `host_hid_on_poll()` ← 报活（透传兜底的武装信号；没有它，真鼠标按住左键时拔线，被控机就一直按住左键） |
| `USBH_GetHidData` 成功之后 | `host_hid_on_report(是否键盘, Com_Buf, len)` ← **透传的数据入口** |
| 同一处 `s == ERR_USB_DISCON` | `host_hid_on_device(是否键盘, 0, 0, 0)`（掉线要释放真实持续态，否则被控机看到按键一直按住） |
| `USBH_EnumRootDevice` 成功之后 | `host_hid_on_device(是否键盘, 1, vid, pid)` |

**补丁 8：关掉官方例程的 `printf`。** `usb_host_config.h` 的 `DEF_DEBUG_PRINTF` 默认是 1，
`DUG_PRINTF` 直接展开成 `printf()`，而本固件**没有 printf 的重定向后端**（我们走
`link_log` → UART3 环形缓冲）。WCH SDK 的 `_write` 是**忙等 USART 标志**的写法，
所以主机栈第一次枚举时就会卡死。补丁 8 把它改成 0。

**主机栈的启动（以前列为"最后一步"，现在已接线）**：官方 HOST_KM 例程要的
TIM3 时基与 `USBH_MainDeal()` 已经由 `host_hid_init()/host_hid_task()` 调起来了 ——
前者是主机栈**轮询真设备**的依据（`InEndpTimeCount` 与端点 `bInterval` 比大小），
后者负责插拔检测、枚举与取数据。`tests/check_wiring.sh` 把这两条钉住了（删掉就红）。

> ⚠ 但**一行都没在实机跑过**：能不能枚举、8K 能到多少、内存/栈够不够，
> 都必须上板子验证。固件只做过逐文件编译，**没有链接过**。

### ★ 这 7 步补丁已被脚本自动化并验证

`tests/prepare_vendor.sh` 把这 7 步补丁**全部自动化执行**（补丁 6/7 的每一处替换都做了唯一匹配校验：
匹配不上就直接报错退出，绝不生成一份"看起来编过了但没接线"的 vendor 副本），
`tests/check_syntax.sh` 随后对**打过补丁的 vendor 栈本身**做语法检查。

当前结果：**本工程 16 个 .c + vendor 5 个 .c，全部干净通过。**
也就是说补丁的正确性不是靠推理，而是**跑出来的**。

要确认你的手工补丁和脚本一致，直接跑：

```sh
EVT=/path/to/EVT/EXAM sh tests/check_syntax.sh
```

⚠️ **注意边界**：`sed` 用的是 `\b` 词边界，所以 `RCC_HBPeriph_USBHSH`（本来就是对的名字）
不会被二次替换成 `...USBHSHH`。

---

## 4. 改完之后的自检

### 4.1 编译期

`usb_hs_select.h` 末尾有一条 `#error` 自检：

```c
#if (USBHS_CONTROLLER != USBHS_CONTROLLER_2)
#error "本项目必须使用 USBHS_CONTROLLER_2 ..."
#endif
```

如果误改回控制器 1 的配对，**编译会立即报错**，不会带到运行期。

### 4.2 确认没有残留的重复定义

```bash
cd <工程>
grep -rn "ifndef USBHS_CONTROLLER" .        # 期望：只剩 usb_hs_select.h 一处
grep -rn "RCC_HBPeriph_USBHS\b" .           # 期望：只剩 usb_hs_select.h 里的设备端定义
grep -rn "RCC_UTMIcmd\b" .                  # 期望：同上
```

三条都应只剩 `usb_hs_select.h`。若有别的文件命中，说明还有没删干净的选择块。

### 4.3 运行期（关键）

| 检查 | 期望 |
|---|---|
| 被控机插 USB1（Type-C） | **同时**出现键盘和鼠标两个设备 |
| 真鼠标插 USB2（双头 Type-A） | RGB 灯从"黄常亮"变"绿常亮"；订阅后收到 `ASYNC_BUTTON` |
| 两者**同时**接 | 移动真鼠标，被控机光标跟着动 —— **说明两组控制器真的都在工作** |

**如果只有一个口工作** → 回到第 4.2 步，99% 是选择块没删干净。

---

## 5. 中断向量对应关系

改完后中断归属如下（`startup` 文件里的向量名固定，只改映射）：

| 中断 | 归属 | 本固件里的处理 |
|---|---|---|
| `USBHS1_IRQn` | **USBHS1 = Device** | 官方设备栈的 `USBHS_IRQHandler` → 展开为 `USBHS1_IRQHandler` ✓ |
| `USBHS2_IRQn` | **USBHS2 = Host** | 官方主机栈的 `USBHSH_IRQHandler` → 展开为 `USBHS2_IRQHandler` |

**两个控制器各有独立中断向量**，这正是能同时工作的硬件基础。

> ⚠️ 本项目**未使用** `EVT/EXAM/USBHS/Host/HOST_KM` 里那个 `USBHS_IRQHandler` 名字给主机用 ——
> 主机栈在 `usb_hs_select.h` 里被显式命名为 `USBHSH_IRQHandler`，避免和设备栈的
> `USBHS_IRQHandler`（= `USBHS1_IRQHandler`）撞名。

---

## 6. 与 `Device_Host_DataTrans` 例程的差异对照

| 项 | 官方 Device_Host_DataTrans | 本项目 |
|---|---|---|
| 集中选择头 | `device_host_trans.h` | `usb_hs_select.h` |
| 默认配对 | `USBHS_CONTROLLER_1`（HS1=Host, HS2=Device） | **`USBHS_CONTROLLER_2`**（HS1=Device, HS2=Host） |
| 改设备头 | 已删选择块 | **需要你删**（第 2 步） |
| 改主机栈 | 已用 `RCC_HBPeriph_USBHSH` / `RCC_Host_UTMIcmd` | **需要你改**（第 3 步） |
| 设备侧内容 | 键盘透传 demo | 复合键鼠 + 注入 + 屏蔽（本项目 `dev_hid.c`） |
| 主机侧内容 | 键盘枚举 demo | 键鼠 HID 解析 → `state.real_*`（本项目 `host_hid.c`） |
| 编译期自检 | 无 | **有**（`#error`） |

**换句话说：官方只给了"能同时跑"的骨架，本项目在骨架上补了三样官方没有的东西 ——
注入与透传的合并、屏蔽语义、以及编译期防呆。**

---

## 7. 如果以后要换成官方配对（HS1=Host / HS2=Device）

1. 改 `usb_hs_select.h`：`USBHS_CONTROLLER` 设为 `USBHS_CONTROLLER_1`，并**同时删掉文件末尾的 `#error` 自检**（或把条件反过来）
2. 硬件上必须把 USB1 改接真键鼠、USB2 改接被控机 —— **但那和本板接线冲突**（USB1 是 Type-C，CC 有 5.1k 下拉，电气上固定为 Device）
3. 所以**不建议改**。这个 `#error` 就是为了防止有人手滑。

---

## 附录：为"厂商驱动认得出来"补的接线（2026-10-15）

厂商的配置软件要跟设备的**厂商接口**说话，光有 VID/PID 不够。为此补了三处：

| 缺口 | 现象 | 接线 |
|---|---|---|
| 厂商接口没有报表描述符 | 主机来读该接口的 report descriptor 吃 STALL → 该接口装不上 HID | 补丁 7b（枚举时留一份）+ `clone_set_aux_report_desc()` + `dev_hid_report_desc_for_iface()` 原样转发。**超长不截断** |
| 厂商接口的端点没使能 | 被控机访问 EP3..EP7 得到**超时**（不是 NAK）→ 驱动判"不支持" | `dev_hid_arm_endpoints()`：使能 + 写 `MAX_LEN` + 置 NAK。调用点：设备初始化 / 软重连 / **`USBHS_Device_Endp_Init()` 末尾（补丁 9，总线复位时它整体重写端点）** |
| MS OS 描述符（0xEE + 扩展兼容 ID）没转发 | 靠 WinUSB 打开设备的厂商软件不认 | 补丁 11/12 抓真设备的这两份（原样），补丁 13/14 原样答回去；请求码对不上就 STALL |

**排查顺序**（上板子时）：设备管理器有没有感叹号 → 是否枚举成功 →
`USB Device Tree Viewer` 对比接口/端点/字符串与真设备是否一致 →
厂商软件是否报"未识别"（是 → 协议层，需抓包）。

**安全开关**：`dev_hid_arm_endpoints()` 改成直接 `return` 即回到"只声明不使能"的旧行为；
克隆本身也可以在硬件页关掉。
