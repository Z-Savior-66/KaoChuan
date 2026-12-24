/**
 * @file    app_cfg.h
 * @brief   YD-WCHV4X7-KIT-002 固件 —— 全局配置、引脚映射、编译开关
 *
 * 引脚来源：SCH_YD-WCHV4X7-KIT-002_2026-10-01.pdf（逐网络标号核对）
 * 芯片来源：CH32V407 数据手册 V1.2（WEU6 = QFN68）
 *
 * 【重要】所有引脚号后括号内是该网络在原理图上的 QFN68 引脚号，
 *         便于对照原理图排查。
 */

#ifndef __APP_CFG_H__
#define __APP_CFG_H__

#include "ch32v4x7.h"
#include "debug.h"

/* ★ USB 双控制器选择 shim 必须最先包含：
 *   它定义 USBHS_CONTROLLER，使官方两套栈头文件里各自那份
 *   控制器选择块整体被跳过，从而让 USBHS1=Device / USBHS2=Host
 *   同时成立。详见本文件头部与本文件同名说明，以及
 *   docs/06-USB栈集成指南.md。 */
#include "usb_hs_select.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =====================================================================
 * 1. 固件标识
 * ===================================================================== */

#define FW_VERSION              0x0129u         /* 1.29: 1KB descriptor pool, NKRO keyboards, vendor channels & passthrough pacing */
#define FW_NAME                 "KM002"

/* 默认 USB 身份（IDENT_LOCAL 时使用）。
 * IDENT_CLONE 时改用从真设备读到的 VID/PID。
 * 选 0x1189/0x8890 为避免与常见外设冲突的通用值，实际产品应换成自己的。 */
#define DEF_USB_VID             0x1189u
#define DEF_USB_PID             0x8890u

/* =====================================================================
 * 2. 时钟
 * =====================================================================
 * system_ch32v4x7.c 使用 SYSCLK_400MHz_HCLK_200MHz_HSE：
 *   SystemClock      = 400MHz（系统时钟）
 *   SystemCoreClock  = 200MHz（HCLK / 内核）
 * HSE = 25MHz（板上 X2，接 PD0/PD1）
 *
 * 注意：数据手册明确要求「以太网或高速 USB 应用不支持 HSI，通常需要使用外部晶体 HSE」，
 *       所以 25MHz 晶振是硬性依赖，未起振时必须报错停止，不能回退到 HSI。
 */
#define APP_HSE_HZ              25000000u
#define APP_CORE_HZ             200000000u

/* =====================================================================
 * 3. 引脚映射（★ 全部来自 002 原理图）
 * ===================================================================== */

/* 控制器分配见 User/usb_hs_select.h（USBHS1=Device / USBHS2=Host） */

/* ---------- 3.1 USB1 = 设备口 → 被控机（Type-C，CC 5.1k 下拉 = Device） ---------- */
#define PIN_USB1_DM_PORT        GPIOA
#define PIN_USB1_DM             GPIO_Pin_11      /* PA11  (46) */
#define PIN_USB1_DP_PORT        GPIOA
#define PIN_USB1_DP             GPIO_Pin_12      /* PA12  (47) */

/* ---------- 3.2 USB2 = 主机口 → CH334P HUB → 双头 Type-A（接真键鼠） ---------- */
#define PIN_USB2_DM_PORT        GPIOB
#define PIN_USB2_DM             GPIO_Pin_6       /* PB6   (61) */
#define PIN_USB2_DP_PORT        GPIOB
#define PIN_USB2_DP             GPIO_Pin_7       /* PB7   (62) */

/* ---------- 3.3 USART2 = CH346C 通道 A（主控制链路） ---------- */
#define UART_CTL                USART2
#define PIN_UART_CTL_TX_PORT    GPIOA
#define PIN_UART_CTL_TX         GPIO_Pin_2       /* PA2   (16) */
#define PIN_UART_CTL_RX_PORT    GPIOA
#define PIN_UART_CTL_RX         GPIO_Pin_3       /* PA3   (17) */
#define PIN_UART_CTL_CTS_PORT   GPIOA
#define PIN_UART_CTL_CTS        GPIO_Pin_0       /* PA0   (14) */
#define PIN_UART_CTL_RTS_PORT   GPIOA
#define PIN_UART_CTL_RTS        GPIO_Pin_1       /* PA1   (15) */
#define UART_CTL_IRQn           USART2_IRQn
#define UART_CTL_IRQHandler     USART2_IRQHandler

/* ---------- 3.4 USART3 = CH346C 通道 B（副链路 / 日志） ---------- */
#define UART_AUX                USART3
#define PIN_UART_AUX_TX_PORT    GPIOB
#define PIN_UART_AUX_TX         GPIO_Pin_10      /* PB10  (42) */
#define PIN_UART_AUX_RX_PORT    GPIOB
#define PIN_UART_AUX_RX         GPIO_Pin_11      /* PB11  (41) */
#define PIN_UART_AUX_CTS_PORT   GPIOB
#define PIN_UART_AUX_CTS        GPIO_Pin_13      /* PB13  (38) */
#define PIN_UART_AUX_RTS_PORT   GPIOB
#define PIN_UART_AUX_RTS        GPIO_Pin_14      /* PB14  (39) */
#define UART_AUX_IRQn           USART3_IRQn
#define UART_AUX_IRQHandler     USART3_IRQHandler

/* ---------- 3.5 以太网 ----------
 * MDI 差分对直连 RJ45 一体化变压器座（HR911105A），MCU 内部含 MAC + 10/100M PHY，
 * 外围只需电容，无需外置 PHY、无需 SPI 网卡芯片。
 * 复位/引脚复用由 ETH 驱动自动处理，此处只登记网口指示灯。
 */
#define PIN_ETH_LED1_PORT       GPIOA
#define PIN_ETH_LED1            GPIO_Pin_4       /* PA4   (19)  ELED1 绿灯 */
#define PIN_ETH_LED2_PORT       GPIOA
#define PIN_ETH_LED2            GPIO_Pin_5       /* PA5   (20)  ELED2 黄灯 */

/* ---------- 3.6 RGB 状态灯（XL-1615RGBC-RF，共阳，低电平点亮） ---------- */
#define PIN_LED_R_PORT          GPIOC
#define PIN_LED_R               GPIO_Pin_13      /* PC13  (2)   LED1 */
#define PIN_LED_G_PORT          GPIOC
#define PIN_LED_G               GPIO_Pin_14      /* PC14  (3)   LED2 */
#define PIN_LED_B_PORT          GPIOC
#define PIN_LED_B               GPIO_Pin_15      /* PC15  (4)   LED3 */
#define LED_ACTIVE_LOW          1

/* ---------- 3.7 用户按键（R13 10k 上拉 + C25 100nF，按下为低） ---------- */
#define PIN_KEY_USER_PORT       GPIOA
#define PIN_KEY_USER            GPIO_Pin_7       /* PA7   (22)  SW1 */
#define KEY_USER_ACTIVE_LOW     1

/* ---------- 3.8 启动 / 调试（仅供记录，不做运行期配置） ----------
 * BOOT0 = PE12 (63)，R7 10k 下拉；ISP 按键把 BOOT0 拉到 3V3
 * BOOT1 = PB2  (27)
 * SWDIO = PA13 (48)，SWCLK = PA14 (52)，J4 未焊接
 */

/* =====================================================================
 * 4. 链路参数
 * ===================================================================== */

/**
 * 串口波特率。
 *
 * ★ CH346 手册约束：工作模式 2（双异步串口）下，多个串口同时使用
 *   且波特率不相同时，若波特率超过 1M 则可能互斥，先打开的优先。
 *   → 因此 UART_CTL 与 UART_AUX **必须使用相同波特率**。
 *
 * 上限：CH346 支持到 15M，但 CH32V407 的 USART 上限 12.5M（原理图标注）。
 * 取 6M 作为默认：留足余量、绝大多数 CH346 驱动与线材都能稳定工作。
 * 若现场线材较差，可降到 3M 或 1.5M；两路必须同步降。
 *
 * ★ 可用编译期宏覆盖（首次上板的安全网）：固件没有运行期波特率回退
 *   （改波特率要靠命令，而命令又需要链路先通），所以如果 6M 在某些
 *   PC/线材上不通，直接这样重编一版即可，不用改代码：
 *       python tools/build.py --define UART_BAUD_DEFAULT=1000000u
 */
#ifndef UART_BAUD_DEFAULT
#define UART_BAUD_DEFAULT       6000000u
#endif
#define UART_BAUD_MIN           115200u
#define UART_BAUD_MAX           12500000u

/* 单链路接收环形缓冲。8K 命令流下按 64 字节/帧、2000 帧/秒估算 ≈ 128KB/s，
 * 4KB 环形缓冲可吸收 30ms 的突发。 */
#define LINK_RX_RING_SIZE       4096u
#define LINK_TX_RING_SIZE       2048u

/**
 * 网络默认参数。
 * 默认走「上位机与板子直连」的场景（与 CAT 那类盒子 192.168.7.1 的思路一致），
 * 独立网段避免与采集流/局域网互抢。
 */
#define NET_IP_DEFAULT          {192, 168, 7, 2}
#define NET_GW_DEFAULT          {192, 168, 7, 1}
#define NET_MASK_DEFAULT        {255, 255, 255, 0}
#define NET_PORT_DEFAULT        17890u          /* 命令端口（与 Apotheosis 局域网调参端口一致） */
#define NET_HOST_TIMEOUT_S      10u             /* ARP/连接保持 */

/* 断连保护：命令通道静默超过该时间 → 停止注入（透传继续） */
#define INJECT_IDLE_TIMEOUT_MS  500u
#define INJECT_IDLE_TIMEOUT_MAX 10000u

/* HID 修饰键的 usage 起始值（左 Ctrl）。0xE0..0xE7 = 8 个修饰键，
 * 与键盘报表 mod 字节的 bit0..bit7 一一对应（state.c 用它做单键屏蔽）。 */
#define HID_MOD_USAGE_BASE      0xE0u

/* =====================================================================
 * 5. HID 输出参数
 * ===================================================================== */

/**
 * 上报率档位 → bInterval（高速周期 = 125us * 2^(bInterval-1)）
 *   bInterval = 1  → 125us  → 8000Hz
 *   bInterval = 2  → 250us  → 4000Hz
 *   bInterval = 3  → 500us  → 2000Hz
 *   bInterval = 4  → 1000us → 1000Hz
 * 这些档位针对 USB1 高速枚举；全速主机上限为 1K。
 */
#define HID_INTERVAL_8K         1u
#define HID_INTERVAL_4K         2u
#define HID_INTERVAL_2K         3u
#define HID_INTERVAL_1K         4u

#define HID_RATE_DEFAULT        RATE_8K

/* ============================================================================
 * 工作模式（2026-10-15 第十一轮）：性能模式 / 透传模式
 * ============================================================================
 * 两者是**取舍**，不是好坏：
 *
 *   性能模式（默认）：把上报间隔改写成 8K（bInterval = 1），真键鼠与注入在
 *     125us 的节拍里合并。端点可以重排、序列号用我们自己的、模板没有键盘接口
 *     时补一个我们自己的 —— 一切为了**注入延迟**和**能用**。
 *
 *   透传模式：**尽量不碰真设备的描述符** —— 端点地址保真（能用真设备的号就用）、
 *     上报间隔保真（不改 bInterval，于是输出节奏跟着真设备走）、序列号保真、
 *     模板没有键盘接口时**不补**（保持忠实）。代价：
 *       · 注入最细也只有真设备那一档（真鼠标 1ms → 注入 1ms 一次）
 *       · 模板（鼠标）若不自带键盘接口，键盘既传不过去也注入不出去
 *     换来的是"**它就是那只鼠标**"：厂商驱动/配置软件、固件更新这类
 *     依赖"逐字节像"的路径成功率最高。
 *
 * ★ 切换模式会改描述符 → 被控机必须重新枚举（约 20ms 断流）。
 *   所以**只能在游戏外切换**，这一点在 README 与界面上都写明。
 */
#define MODE_PERF               0u      /* 性能模式：8K 合并（默认）        */
#define MODE_GAMEPAD            2u
#define MODE_PASSTHROUGH        1u      /* 透传模式：描述符保真、节奏跟随    */
#define MODE_DEFAULT            MODE_PERF

/* 上位机用来协商能力的固件 API 版本。
 * 加命令/改响应格式就 +1，上位机据此判断"这台板子支不支持某个功能"。 */
#define FW_API_VERSION          14u

/* 轨迹细分：把一个上报周期里的大位移摊到多个周期，提升观感平滑度。
 * ★ 架构约束：默认关闭。Apotheosis 的 directSend 语义要求"一帧位移一帧发完"，
 *   开启细分会污染它依赖的时间戳。只有在明确需要平滑时才由上位机打开。 */
#define SMOOTH_DEFAULT_ON       0u
#define SMOOTH_STEPS_DEFAULT    1u
#define SMOOTH_STEPS_MAX        16u
/* 细分时单个上报周期、单轴允许的最大步长（像素）。越小越平滑、但追上目标越慢。 */
#define SMOOTH_MAXSTEP_DEFAULT  8u

/* 注入键盘卡键保护：注入的键超过此时长仍未被释放 → 强制释放 */
#define KBD_HOLD_GUARD_MS       2000u
/* 注入鼠标按键卡键保护 */
#define BTN_HOLD_GUARD_MS       5000u

/* 真实键盘屏蔽的默认时效（CMD_MASK_KBD_TIME 未指定时的兜底） */
#define KBD_MASK_MAX_MS         60000u

/* =====================================================================
 * 6. 真实输入侧的兜底
 * ===================================================================== */

/**
 * 真实键鼠"持续态"的兜底释放窗口（ms）。
 *
 * 背景：注入侧有三层兜底（kbd_hold_guard / BTN_HOLD_GUARD / 断连保护），
 * 而**透传侧一条都没有**。真鼠标按住左键时被拔掉（或 USB 主机栈不再回调）
 * 时，`g_real.btn_mask` 会永远保持 0x01 —— 被控机上就是"左键一直按住"。
 *
 * ★ 为什么判据不是"多久没收到报表"：HID 鼠标**只在变化时才报表**，
 *   "按住左键不动"本来就可能几十秒没有任何报文，按"静默"判定会误伤正常使用。
 *   所以判据是"USB 主机栈多久没能**服务**这个设备"（枚举/端点轮询是否还在跑），
 *   由 host_hid 侧每个主循环迭代调 state_real_note_alive() 报活。
 */
#define REAL_HOST_SILENCE_GUARD_MS  1000u

/* =====================================================================
 * 6. 运行配置枚举（state / link / dispatch / dev_hid 共用）
 * =====================================================================
 * 注意：这些宏也出现在线协议里（CMD_SET_PASSMODE 等），但它们本质是
 * "运行期配置取值"，所以定义在这里而不是 proto.h —— 否则 state.c 这种
 * 纯行为模块会被迫依赖线协议头文件。
 */

/** 透传模式：只控制"真实输入是否透传"，注入永远开启 */
#define PASS_BOTH               0u      /* 键鼠都透传（默认）      */
#define PASS_KBD_ONLY           1u      /* 只透传键盘              */
#define PASS_MOUSE_ONLY         2u      /* 只透传鼠标              */
#define PASS_OFF                3u      /* 都不透传（纯注入机）    */

/** HID 上报率档位 → bInterval 见第 5 节的 HID_INTERVAL_* */
#define RATE_1K                 0u
#define RATE_2K                 1u
#define RATE_4K                 2u
#define RATE_8K                 3u

/** 链路 ID（统计与异步事件用） */
#define LINK_NONE               0u
#define LINK_UART2              1u
#define LINK_UART3              2u
#define LINK_ETH                3u

/** 鼠标按键位（与 HID 报表 bit0..bit4 对齐） */
#define BTN_L                   0x01u
#define BTN_R                   0x02u
#define BTN_M                   0x04u
#define BTN_S1                  0x08u
#define BTN_S2                  0x10u

/** 设备身份策略 */
#define IDENT_LOCAL             0u      /* 用固件自带 VID/PID                */
#define IDENT_CLONE             1u      /* 用真设备读到的 VID/PID（透传克隆） */
#define IDENT_DEFAULT           IDENT_CLONE /* Wait for a valid physical source, then clone automatically. */

/* =====================================================================
 * 7. 编译开关
 * ===================================================================== */

#define CFG_ENABLE_UART_CTL     1   /* USART2 主控制通道 */
#define CFG_ENABLE_UART_AUX     1   /* USART3 副控制通道 */
#define CFG_ENABLE_ETH          1   /* 以太网 UDP */

#define CFG_ENABLE_HOST_HID     1   /* USB Host 读真键鼠（透传来源） */
#define CFG_ENABLE_DEV_HID      1   /* USB Device 输出（被控机侧）   */

/* 调试日志：走 UART_AUX，以 "\r\n#" 开头，与二进制帧（0xA5 5C）不会混淆。
 * 量产建议关闭（也可不加代码地用 -DCFG_DEBUG_LOG=0 关掉）。 */
#ifndef CFG_DEBUG_LOG
#define CFG_DEBUG_LOG           1
#endif

/* 配置持久化：把运行参数写入 Flash 末页 */
#define CFG_ENABLE_FLASH_CFG    1

/**
 * 配置页地址 = Flash **最后一页**（4KB）。
 *
 *   0x08000000 + 992KB - 4KB = 0x080F7000      （992KB = 0xF8000，见 docs/00 资料索引）
 *
 * ★★ 2026-10-15 二轮审计修正：原来写的是 **0x080F0000**（960KB 偏移），
 *    注释却说"最后一页" —— 两者差了 32KB。固件镜像远小于 960KB，所以按旧值
 *    也不会踩到代码；但一旦镜像长到 960KB 以上，"存配置"就会把**自己的代码擦掉**。
 *
 * ★ 这里依赖"Flash = 992KB"这个事实，而官方 EVT 的 linker 脚本里出现过
 *   FLASH-576K / FLASH-512K 的配置说法 —— 也就是说容量本身**必须上板子核对**。
 *   为此 cfg_store_save() 写完会**回读校验**：地址非法/写不进去 → 记故障并保持
 *   "配置无效"（下次上电用默认值），**不会假装存成功**。
 *   上板子第一件事：发一条 CMD_SAVE_CONFIG，看日志是 "cfg: saved" 还是
 *   "cfg: 回读校验失败"。
 */
#define CFG_FLASH_ADDR          0x080F7000u
#define CFG_FLASH_MAGIC         0x4B4D3032u      /* "KM02" */

/* 地址必须 4KB 对齐（页擦除的要求）；写错在这里就编译不过，而不是上板子才炸 */
#if ((CFG_FLASH_ADDR & 0xFFFu) != 0u)
#error "CFG_FLASH_ADDR 必须 4KB 对齐"
#endif

/* =====================================================================
 * 8. 定时节拍
 * ===================================================================== */

/* 主节拍定时器（TIM4）：用于超时管理、状态灯、断连保护。
 * 100us 一拍，1ms = 10 拍。 */
#define TICK_HZ                 10000u
#define TICK_US                 100u
#define TICKS_PER_MS            (TICK_HZ / 1000u)

#ifdef __cplusplus
}
#endif
#endif /* __APP_CFG_H__ */
