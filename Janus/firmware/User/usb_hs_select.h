/**
 * @file    usb_hs_select.h
 * @brief   ★ USB 双控制器选择 shim —— 本项目最关键的一处集成适配
 *
 * ============================================================================
 * 为什么必须有这个文件
 * ============================================================================
 *
 * CH32V407 有两组完全独立的 USB 2.0 高速控制器：
 *     USBHS1 → PA11/PA12（板上 USB1 Type-C）
 *     USBHS2 → PB6/PB7  （板上 USB2 → CH334P HUB → 双 Type-A）
 *
 * 本项目的需求是【两组同时使用】：
 *     USBHS1 = Device（被控机侧，输出复合键鼠）
 *     USBHS2 = Host  （真实键鼠侧，读取透传来源）
 *
 * 而 WCH 官方例程给的两套栈，各自都带一个**同名**的控制器选择块：
 *
 *   设备栈 ch32v407_usbhs_device.h：
 *       #ifndef USBHS_CONTROLLER
 *       #define USBHSD              USBHS1D / USBHS2D
 *       #define RCC_HBPeriph_USBHS  RCC_HBPeriph_USBHS1 / 2
 *       #define RCC_UTMIcmd(x)      RCC_UTMI1cmd / 2cmd
 *       #define USBHS_IRQn          USBHS1_IRQn / 2_IRQn
 *       #define USBHS_IRQHandler    USBHS1_IRQHandler / 2
 *       #define USBHS_EXTI_Line     EXTI_Line18 / 20
 *       #define USBHSD_UEP_*_BASE   0x400240xx / 0x400234xx
 *       #endif
 *
 *   主机栈 ch32v407_usbhs_host.h（和 app_km.h 里又抄了一份）：
 *       #ifndef USBHS_CONTROLLER
 *       #define USBHSH              USBHS1H / USBHS2H
 *       #define RCC_HBPeriph_USBHS  ←★ 和设备栈同名！
 *       #define RCC_UTMIcmd(x)      ←★ 和设备栈同名！
 *       #endif
 *
 * 后果（这是实测确认过的，不是推测）：
 *   1. 两个块的守卫都是 `#ifndef USBHS_CONTROLLER`，**先被包含的那个定义完，
 *      后一个整块被跳过** —— 于是另一个栈的 USBHSD / USBHSH 根本没定义，直接编译不过。
 *   2. 即使强行绕过守卫，`RCC_HBPeriph_USBHS` 和 `RCC_UTMIcmd` 是**同名宏却要指向
 *      不同控制器**，必然有一个栈拿到错的时钟/UTMI 控制，表现是
 *      "一个口能枚举、另一个口完全没反应" —— 这类问题极难排查。
 *
 * ============================================================================
 * 官方自己怎么解的
 * ============================================================================
 *
 * 官方例程 `EVT/EXAM/USBHS/Device_Host/Device_Host_DataTrans/` 就是
 * "设备 + 主机同时用"，它的做法是：
 *
 *   · 把控制器选择块**集中到一个头文件** `device_host_trans.h`
 *   · 把设备头里那份选择块**删掉**（该例程的 ch32v407_usbhs_device.h
 *     已无 `#ifndef USBHS_CONTROLLER` 块，只剩 UEP 宏与 API）
 *   · 主机栈改用**不冲突的名字**：`RCC_HBPeriph_USBHSH`、`RCC_Host_UTMIcmd`
 *
 * 本文件照这个思路做，但**配对方式与官方相反** —— 因为官方那块板的接线
 * 是 USBHS1=Host / USBHS2=Device，而 YD-WCHV4X7-KIT-002 是：
 *
 *     板上 USB1 Type-C（PA11/PA12） = USBHS1 = 设备口 → 被控机
 *     板上 USB2 Type-A（PB6/PB7）   = USBHS2 = 主机口 → 真键鼠
 *
 * 对应官方宏里的 `USBHS_CONTROLLER == USBHS_CONTROLLER_2` 分支
 * （USBHSH=USBHS2H + USBHSD=USBHS1D）。
 *
 * ============================================================================
 * 使用方法
 * ============================================================================
 *
 * 1) 本文件必须**第一个**被包含（早于任何 USB 栈头文件）。
 *    在 `ch32v4x7_conf.h` 顶部加：`#include "usb_hs_select.h"`
 *
 * 2) 按 docs/06-USB栈集成指南.md 对 3 个官方文件打补丁
 *    （删两处选择块 + 改主机栈里 2 个宏名）。
 *
 * 3) 之后正常 include 官方栈头文件即可，它们的选择块会被本文件的
 *    `#define USBHS_CONTROLLER` 整体跳过。
 */

#ifndef __USB_HS_SELECT_H__
#define __USB_HS_SELECT_H__

/* =====================================================================
 * 控制器配对（★ 与本板接线一致，不要随意改）
 * =====================================================================
 * USBHS_CONTROLLER_1 分支 = 官方默认 = USBHS1=Host / USBHS2=Device
 * USBHS_CONTROLLER_2 分支 = 本项目     = USBHS2=Host / USBHS1=Device
 */

#define USBHS_CONTROLLER_1      1
#define USBHS_CONTROLLER_2      2

#ifndef USBHS_CONTROLLER
#define USBHS_CONTROLLER        USBHS_CONTROLLER_2
#endif

/* =====================================================================
 * 设备端：USBHS1（PA11/PA12）→ 复合键鼠 → 被控机
 * =====================================================================
 * 提供给设备栈（ch32v407_usbhs_device.c/h）使用的名字：
 *   USBHSD、USBHS_IRQn、USBHS_IRQHandler、USBHS_EXTI_Line、
 *   RCC_HBPeriph_USBHS、RCC_UTMIcmd、USBHSD_UEP_*_BASE
 */

#if (USBHS_CONTROLLER == USBHS_CONTROLLER_2)

/* ---- 设备端 = USBHS1 ---- */
#define USBHSD                  USBHS1D
#define USBHS_IRQn              USBHS1_IRQn
#define USBHS_IRQHandler        USBHS1_IRQHandler
#define USBHS_EXTI_Line         EXTI_Line18

/* 设备栈的 .c 用的是这两个"通用名"，必须指向设备端控制器 */
#define RCC_HBPeriph_USBHS      RCC_HBPeriph_USBHS1
#define RCC_UTMIcmd(x)          RCC_UTMI1cmd(x)

/* 设备端点寄存器基址（控制器 1） */
#define USBHSD_UEP_RXDMA_BASE   0x40024024
#define USBHSD_UEP_TXDMA_BASE   0x40024040
#define USBHSD_UEP_TXLEN_BASE   0x400240A0
#define USBHSD_UEP_TXCTL_BASE   0x400240A2

/* ---- 主机端 = USBHS2 ---- */
#define USBHSH                  USBHS2H
#define RCC_HBPeriph_USBHSH     RCC_HBPeriph_USBHS2
#define RCC_Host_UTMIcmd(x)     RCC_UTMI2cmd(x)
#define EXTI_HOST               EXTI_Line20

/* 主机栈的中断（官方 Host 例程用 EXTI + 自己的 handler） */
#define USBHSH_IRQn             USBHS2_IRQn
#define USBHSH_IRQHandler       USBHS2_IRQHandler

#else /* USBHS_CONTROLLER_1：官方默认配对（本项目不用，保留以便对照） */

#define USBHSH                  USBHS1H
#define RCC_HBPeriph_USBHSH     RCC_HBPeriph_USBHS1
#define RCC_Host_UTMIcmd(x)     RCC_UTMI1cmd(x)
#define EXTI_HOST               EXTI_Line18

#define USBHSD                  USBHS2D
#define USBHS_IRQn              USBHS2_IRQn
#define USBHS_IRQHandler        USBHS2_IRQHandler
#define USBHS_EXTI_Line         EXTI_Line20
#define RCC_HBPeriph_USBHS      RCC_HBPeriph_USBHS2
#define RCC_UTMIcmd(x)          RCC_UTMI2cmd(x)

#define USBHSD_UEP_RXDMA_BASE   0x40023424
#define USBHSD_UEP_TXDMA_BASE   0x40023440
#define USBHSD_UEP_TXLEN_BASE   0x400234A0
#define USBHSD_UEP_TXCTL_BASE   0x400234A2

#define USBHSH_IRQn             USBHS1_IRQn
#define USBHSH_IRQHandler       USBHS1_IRQHandler

#endif

/* =====================================================================
 * 自检：编译期确认配对没被改错
 * ===================================================================== */

#if (USBHS_CONTROLLER != USBHS_CONTROLLER_2)
#error "本项目必须使用 USBHS_CONTROLLER_2（USBHS1=Device→被控机, USBHS2=Host→真键鼠）。\
若确实要改成官方默认配对，请同时改 docs/06-USB栈集成指南.md 与本文件注释，\
并确认板子上 USB1/USB2 的接线未变。"
#endif

#endif /* __USB_HS_SELECT_H__ */
