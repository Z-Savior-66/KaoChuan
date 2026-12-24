/**
 * @file    host_hub_km002.c
 * @brief   ★ 自研补丁：USB HUB 下游设备枚举与轮询（实现）
 *
 * 背景与调用约定见 `host_hub_km002.h`。
 *
 * ---------------------------------------------------------------------------
 * 与官方代码的关系
 * ---------------------------------------------------------------------------
 * 本文件**不修改**官方 USB 栈：它只调用官方已经提供、但从未被串起来的底层函数
 * （`HUB_GetPortStatus` / `HUB_SetPortFeature` / `HUB_ClearPortFeature` /
 *  `USBH_EnumHubPortDevice` / `USBH_EnumHidDevice` / `KB_AnalyzeKeyValue` /
 *  `KB_SetReport`），把"下行口复位 → 枚举 → 轮询"这条链补完整。
 *
 * 官方 `app_km.c` 里的 `HUB_Port_PreEnum1/2` 没有调用者，本文件补全调用流程。
 * USB 2.0 §11.12.4：位图 bit0 是 HUB 自身，bitN 才是 1 基的端口 N；
 * 请求中的 wIndex 也使用同一个 1 基端口号。
 *
 * ---------------------------------------------------------------------------
 * ★★ 一个必须知道的硬件限制（实测后需确认）
 * ---------------------------------------------------------------------------
 * 本板真键鼠走的是 **高速 HUB（CH334P）**，而 USB 2.0 规范要求：高速主机要访问
 * HUB 下游的全速/低速设备时，必须发 **SPLIT 事务**。
 * 查 CH32V4x7 的寄存器定义，控制器**有** SPLIT 相关位
 * （`USBHS_UH_SPLIT_VALID` / `R32_UH_SPLIT_DATA`），但官方 `ch32v407_usbhs_host.c`
 * **完全没有使用它们**（没有任何 SPLIT 逻辑）。
 *
 * 当前处理（v1.02）：
 *   · 高速鼠标（1K/8K 游戏鼠标）挂在 HUB 后 → 全链路高速，**应该正常**
 *   · 全速键盘/鼠标挂在 HUB 后 → 自动将 USBHS2/HUB 上游切为 FS，再重枚举。
 *     这样不需要 SPLIT；USBHS1 设备口的上报率独立。混接 HS 设备时整个 Host 总线降速。
 *
 * 若要混接 HS/FS 仍保持高速上游，需补真正的 SPLIT；LS 设备还需要 PRE 支持。
 * 不能从鼠标的轮询率（例如 1K）推断 USB 总线速率，应以端口状态位为准。
 */

#include "host_hub_km002.h"
#include "usb/app_km.h"              /* USBH_EnumHubPortDevice / USBH_EnumHidDevice / KB_* */
#include "usb/usb_host_hub.h"        /* HUB_GetPortStatus / SetPortFeature / ClearPortFeature */
#include "usb/ch32v407_usbhs_host.h" /* USBHSH_SetSelfAddr */
#include "clone_control.h"
#include "clone_stream.h"
#include "hid_diag.h"
#include "runtime_perf.h"
#include <string.h>
#include "link.h"
#include "host_hid.h"                /* 应用层回调 host_hid_on_report / on_device */
#include "safety.h"                  /* safety_feed_watchdog：长阻塞路径里喂狗 */

void link_log(const char *fmt, ...);

/* 下行口 slot（0 基）→ HostCtl[] 槽位：0 号给根设备，1..N 给下行设备 */
#define HOST_HUB_DEV_SLOT(slot)     ((uint8_t)(1u + (slot)))

void host_hub_select(uint8_t usb_port)
{
    /* 与 HUB 通信前把主机自地址切回 HUB */
    USBHSH_SetSelfAddr(RootHubDev[usb_port].bAddress);
}

uint8_t host_hub_task(uint8_t usb_port)
{
    uint8_t  hub_idx;
    uint8_t  s;
    uint8_t  change;
    uint8_t  port;
    uint8_t  slot;
    uint8_t  dev_idx;
    uint8_t  tried;
    uint8_t  i;
    uint8_t  buf[8];
    uint8_t  addr = 0u;
    uint8_t  type = 0u;
    uint16_t len;
    uint16_t vid;
    uint16_t pid;

    if (RootHubDev[usb_port].bType != USB_DEV_CLASS_HUB)
    {
        return ERR_USB_UNKNOWN;         /* 根口不是 HUB：本函数无事可做 */
    }
    if (RootHubDev[usb_port].bStatus < ROOT_DEV_SUCCESS)
    {
        return ERR_USB_UNKNOWN;         /* HUB 自身还没枚举完 */
    }

    hub_idx = RootHubDev[usb_port].DeviceIndex;

    /* ---- 节拍：复用 TIM3 中断累加的 InEndpTimeCount，与官方 HID 轮询同一套 ---- */
    if (HostCtl[hub_idx].Interface[0].InEndpNum == 0u)              { return ERR_USB_UNKNOWN; }
    if (HostCtl[hub_idx].Interface[0].InEndpInterval[0] == 0u)      { return ERR_USB_UNKNOWN; }
    if (!host_hid_poll_due(hub_idx,0,0)) { return ERR_USB_UNKNOWN; }

    /* ---- 读 HUB 的端口变化位图（bit0 = HUB，bitN = 端口 N） ---- */
    host_hub_select(usb_port);
    len = 0u;
    s = host_hid_read_data(usb_port, hub_idx, 0, 0, Com_Buf, &len);
    if ((s != ERR_SUCCESS) || (len == 0u))
    {
        return ERR_USB_UNKNOWN;
    }
    change = Com_Buf[0];
    if (change == 0u)
    {
        return ERR_USB_UNKNOWN;         /* 没有端口变化 */
    }

    for (port = 1u; port <= RootHubDev[usb_port].bPortNum; port++)
    {
        if ((change & (uint8_t)(1u << port)) == 0u)
        {
            continue;
        }

        slot = (uint8_t)(port - 1u);

        host_hub_select(usb_port);
        s = HUB_GetPortStatus(usb_port, RootHubDev[usb_port].bEp0MaxPks, port, buf);
        if (s != ERR_SUCCESS)
        {
            continue;
        }

        /* 先清连接变化标志，再重读一次状态 */
        if ((buf[2] & 0x01u) != 0u)
        {
            /* 快速换设备时可能只读到重新连接后的状态；连接变化仍须废弃旧描述符。 */
            if (RootHubDev[usb_port].Device[slot].bStatus != 0u)
            {
                dev_idx = HOST_HUB_DEV_SLOT(slot);
                host_hid_forget_device(dev_idx);
                memset(&HostCtl[dev_idx], 0, sizeof(HOST_CTL));
                memset(&RootHubDev[usb_port].Device[slot], 0, sizeof(HUB_DEVICE));
            }
            (void)HUB_ClearPortFeature(usb_port, RootHubDev[usb_port].bEp0MaxPks,
                                       port, HUB_C_PORT_CONNECTION);
            Delay_Ms(2);
            host_hub_select(usb_port);
            if (HUB_GetPortStatus(usb_port, RootHubDev[usb_port].bEp0MaxPks, port, buf) != ERR_SUCCESS)
            {
                continue;
            }
        }

        /* ------------------------- 拔出 ------------------------- */
        if ((buf[0] & 0x01u) == 0u)
        {
            if (RootHubDev[usb_port].Device[slot].bStatus != 0u)
            {
                dev_idx = HOST_HUB_DEV_SLOT(slot);
                link_log("hub port %u out", (unsigned)port);
                host_hid_forget_device(dev_idx);
                HostCtl[dev_idx].InterfaceNum = 0u;
                memset(&RootHubDev[usb_port].Device[slot], 0, sizeof(HUB_DEVICE));
            }
            continue;
        }

        /* ------------------- 已枚举成功：不重复复位 ------------------- */
        if (RootHubDev[usb_port].Device[slot].bStatus >= ROOT_DEV_SUCCESS)
        {
            continue;
        }

        /* ------------------------- 复位该下行口 ------------------------- */
        host_hub_select(usb_port);
        (void)HUB_SetPortFeature(usb_port, RootHubDev[usb_port].bEp0MaxPks, port, HUB_PORT_RESET);

        tried = 0u;
        do
        {
            Delay_Ms(1);
            /* 这个轮询最多 100ms，加上后面的枚举重试，整段可能到几百 ms：
             * 每圈喂一次狗，避免被看门狗复位（实测教训见 safety.c 注释） */
            safety_feed_watchdog();
            host_hub_select(usb_port);
            if (HUB_GetPortStatus(usb_port, RootHubDev[usb_port].bEp0MaxPks, port, buf) != ERR_SUCCESS)
            {
                break;
            }
            tried++;
        } while (((buf[2] & 0x10u) == 0u) && (tried < 100u));

        host_hub_select(usb_port);
        (void)HUB_ClearPortFeature(usb_port, RootHubDev[usb_port].bEp0MaxPks, port, HUB_C_PORT_RESET);
        Delay_Ms(20);

        if ((buf[0] & 0x01u) == 0u)
        {
            continue;                   /* 复位后又掉了 */
        }

        link_log("hub port %u status=%02X%02X change=%02X%02X", (unsigned)port,
                 (unsigned)buf[1], (unsigned)buf[0], (unsigned)buf[3], (unsigned)buf[2]);

        /* 只有 FS 子设备需要此回退：HS 子设备继续保留原速率，LS 还需要 PRE 支持。
         * 根速率直接读硬件，官方 EnableRootHubPort 的 bSpeed 在 SOF 已开时可能未更新。
         * 此时尚未给子设备分配地址，交回 host_hid_task 重置整个 Host 总线更安全。 */
        if ((buf[0] & 0x03u) == 0x03u && (buf[1] & 0x06u) == 0u &&
            (USBHSH->CFG & USBHS_UH_FORCE_FS) == 0u &&
            USBHSH_CheckRootHubPortSpeed() == USB_HIGH_SPEED)
        {
            link_log("hub port %u FS device: request Host FS fallback", (unsigned)port);
            return HOST_HUB_NEEDS_FULL_SPEED;
        }

        /* ------------------------- 枚举下游设备 ------------------------- */
        dev_idx = HOST_HUB_DEV_SLOT(slot);
        host_hid_forget_device(dev_idx);
        memset(&HostCtl[dev_idx], 0, sizeof(HOST_CTL));
        memset(&RootHubDev[usb_port].Device[slot], 0, sizeof(HUB_DEVICE));
        RootHubDev[usb_port].Device[slot].DeviceIndex = dev_idx;
        RootHubDev[usb_port].Device[slot].bStatus = ROOT_DEV_CONNECTED;
        RootHubDev[usb_port].Device[slot].bEp0MaxPks = 8u;   /* 取到描述符后会被修正 */

        /* ★ 关键：下行口的复位是 HUB 做的（不是根口复位），主机自地址此时还停在
         *   HUB 上；而复位后下游设备在默认地址 0。必须先归 0 才能取描述符，
         *   之后由 SetUsbAddress 分配正式地址。
         *   （官方对根口做的正是这件事：USBHSH_ResetRootHubPort 里 SetSelfAddr(0)） */
        USBHSH_SetSelfAddr(0x00);

        RootHubDev[usb_port].Device[slot].bSpeed=(buf[1]&4u)?USB_HIGH_SPEED:(buf[1]&2u)?USB_LOW_SPEED:USB_FULL_SPEED;
        host_hid_capture_begin(dev_idx,RootHubDev[usb_port].Device[slot].bSpeed);
        s = USBH_EnumHubPortDevice(usb_port, slot, &addr, &type);
        host_hid_diag_enum(dev_idx,1u,s);
        if (s != ERR_SUCCESS)
        {
            link_log("hub port %u enum FAIL %02X", (unsigned)port, (unsigned)s);
            RootHubDev[usb_port].Device[slot].bStatus = ROOT_DEV_FAILED;
            host_hub_select(usb_port);
            continue;
        }

        RootHubDev[usb_port].Device[slot].bAddress = addr;
        RootHubDev[usb_port].Device[slot].bType = type;
        RootHubDev[usb_port].Device[slot].bStatus = ROOT_DEV_SUCCESS;

        vid = (uint16_t)DevDesc_Buf[8] | ((uint16_t)DevDesc_Buf[9] << 8);
        pid = (uint16_t)DevDesc_Buf[10] | ((uint16_t)DevDesc_Buf[11] << 8);
        link_log("hub port %u dev %04X:%04X type %02X", (unsigned)port,
                 (unsigned)vid, (unsigned)pid, (unsigned)type);

        if (type != USB_DEV_CLASS_HID)
        {
            host_hub_select(usb_port);
            continue;                   /* 非 HID：不继续枚举 */
        }

        /* 继续 HID 枚举：报表描述符在这里读出（会回调 host_hid_on_report_desc） */
        s = USBH_EnumHidDevice(usb_port, dev_idx, RootHubDev[usb_port].Device[slot].bEp0MaxPks);
        host_hid_diag_enum(dev_idx,2u,s);
        if (s != ERR_SUCCESS)
        {
            link_log("hub port %u hid enum FAIL %02X", (unsigned)port, (unsigned)s);
            RootHubDev[usb_port].Device[slot].bStatus = ROOT_DEV_FAILED;
            host_hub_select(usb_port);
            continue;
        }

        host_hid_on_device(dev_idx, 1u, vid, pid);

        host_hub_select(usb_port);
    }

    return ERR_SUCCESS;
}

void host_hub_hid_poll(uint8_t usb_port)
{
    uint8_t  slot;
    uint8_t  dev_idx;
    uint8_t  intf_num;
    uint8_t  in_num;
    uint8_t  s;
    uint16_t len;

    if (RootHubDev[usb_port].bStatus < ROOT_DEV_SUCCESS) { return; }
    if (RootHubDev[usb_port].bType != USB_DEV_CLASS_HUB) { return; }

    for (slot = 0u; slot < RootHubDev[usb_port].bPortNum; slot++)
    {
        if (RootHubDev[usb_port].Device[slot].bStatus < ROOT_DEV_SUCCESS) { continue; }
        if (RootHubDev[usb_port].Device[slot].bType != USB_DEV_CLASS_HID) { continue; }

        dev_idx = RootHubDev[usb_port].Device[slot].DeviceIndex;

        /* ★ 主机自地址切到该下游设备（唯一能"同时对 HUB 与下游设备说话"的办法） */
        USBHSH_SetSelfAddr(RootHubDev[usb_port].Device[slot].bAddress);

        for (intf_num = 0u; intf_num < HostCtl[dev_idx].InterfaceNum; intf_num++)
        {
            for (in_num = 0u; in_num < HostCtl[dev_idx].Interface[intf_num].InEndpNum; in_num++)
            {
                if (!clone_stream_can_receive_endpoint(dev_idx,HostCtl[dev_idx].Interface[intf_num].InEndpAddr[in_num])) {
                    if(host_hid_poll_blocked(dev_idx,intf_num,in_num))hid_diag_backpressure(dev_idx,intf_num,in_num);
                    continue;
                }
                if (!host_hid_poll_due(dev_idx,intf_num,in_num)) { continue; }
                link_poll_fast();
                len = 0u;
                s = host_hid_read_data(usb_port, dev_idx, intf_num, in_num, Com_Buf, &len);
                if (s == ERR_SUCCESS)
                {
                    /* 原始报表 → 应用层（过滤/合并是 state.c 的职责，这里不做） */
                    host_hid_on_packet(dev_idx, intf_num,in_num, Com_Buf, len);

                    /* 键盘接口还要回 LED 状态；鼠标接口不能走这个解析
                     * （会把位移字节误判成 LED 用法） */
                    if (HostCtl[dev_idx].Interface[intf_num].Type == DEC_KEY &&
                        host_hid_keyboard_payload_valid(dev_idx,intf_num,Com_Buf,len))
                    {
                        KB_AnalyzeKeyValue(dev_idx, intf_num, Com_Buf, len);
                        if (HostCtl[dev_idx].Interface[intf_num].SetReport_Flag && !clone_control_host_busy(dev_idx))
                        {
                            uint32_t began=runtime_perf_now_us();
                            uint8_t result=KB_SetReport(usb_port, dev_idx,
                                               RootHubDev[usb_port].Device[slot].bEp0MaxPks,
                                               intf_num);
                            hid_diag_control(dev_idx,intf_num,in_num,runtime_perf_now_us()-began,result);
                        }
                    }
                }
                else if (s == (USB_PID_STALL | ERR_USB_TRANSFER) && !clone_control_host_busy(dev_idx))
                {
                    uint32_t began=runtime_perf_now_us();
                    uint8_t result=USBH_ClearEndpStall(
                        usb_port, HostCtl[dev_idx].Interface[intf_num].InEndpAddr[in_num] | 0x80);
                    hid_diag_control(dev_idx,intf_num,in_num,runtime_perf_now_us()-began,result);
                    if(result==ERR_SUCCESS)HostCtl[dev_idx].Interface[intf_num].InEndpTog[in_num] = 0u;
                }
                else if (s == ERR_USB_DISCON)
                {
                    return;                 /* 设备掉了，交给下一轮插拔处理 */
                }
                else
                {
                    /* 其它错误：忽略，下个周期重试 */
                }
            }
        }

        /* 轮询完该设备，把自地址切回 HUB */
        host_hub_select(usb_port);
    }
}
