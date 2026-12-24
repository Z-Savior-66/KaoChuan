/**
 * @file    host_hid.c
 * @brief   USB 主机层实现
 *
 * 结构与官方例程 USBHS/Host/HOST_KM/User/USB_Host/ 对齐：
 *   · 用 USBHS2 控制器做 Host
 *   · 经 HUB（板载 CH334P）枚举下游设备
 *   · 按各自 bInterval 轮询 HID 中断 IN 端点
 *
 * ★ 关键约定：本层拿到的报表是**未经任何过滤的原始值**，直接交给 state.c。
 *   屏蔽（按键/轴/键盘）全部由 state.c 在合并前完成 —— 这样上位机才能
 *   "看到真实值"同时又"透传被过滤后的值"（架构契约 R1/R3）。
 */

#include "host_hid.h"
#include "host_hub_km002.h"   /* [KM002 自研] HUB 下游设备枚举（板上真键鼠挂在 CH334P 后面） */
#include "safety.h"           /* safety_feed_watchdog：长阻塞路径前后喂狗 */
#include "state.h"
#include "dispatch.h"
#include "hid_report_map.h"
#include "hid_clone.h"   /* CLONE_*_MAX 缓冲上限 */
#include "irq_guard.h"
#include "clone_source.h"
#include "clone_stream.h"
#include "link.h"
#include "hid_diag.h"
#include "hid_cadence.h"
#include "runtime_perf.h"
#include "usb/ch32v407_usbhs_host.h"
#include "usb/usb_host_hid.h"
#include "usb/usb_host_config.h"
#include "usb/app_km.h"
#include <string.h>

void link_log(const char *fmt, ...);

/* ============================ 内部状态 ============================ */

static uint8_t  s_kbd_present = 0u;
static uint8_t  s_ms_present  = 0u;
static uint16_t s_kbd_vid = 0u, s_kbd_pid = 0u;
static uint16_t s_ms_vid  = 0u, s_ms_pid  = 0u;

#define HOST_DEVICE_COUNT (DEF_TOTAL_ROOT_HUB * DEF_ONE_USB_SUP_DEV_TOTAL)
#define HOST_KIND_KEYBOARD 1u
#define HOST_KIND_MOUSE 2u
#define HOST_KIND_GAMEPAD 3u
_Static_assert(HOST_DEVICE_COUNT<=HID_DIAG_DEVICES,"Increase the diagnostics device schema bound");
_Static_assert(DEF_INTERFACE_NUM_MAX<=HID_DIAG_INTERFACES,"Increase the diagnostics interface schema bound");
typedef struct {
    uint8_t kind, buttons, modifiers, keys[6], kbd_bitmap[32], trace_left;
    uint8_t transport_errors;
    uint32_t transport_bad_since;
    union { hid_mouse_map_t mouse; hid_kbd_layout_t keyboard; hid_gamepad_map_t gamepad; };
    uint8_t gamepad_report[20];
} host_interface_t;
typedef struct {
    uint8_t online;
    uint16_t vid, pid;
    host_interface_t interface[DEF_INTERFACE_NUM_MAX];
} host_device_t;
static host_device_t s_devices[HOST_DEVICE_COUNT];
static uint8_t s_enum_diag[HID_DIAG_DEVICES][2];
static void note_keyboard_transport(uint8_t d,uint8_t iface,uint8_t result);
void host_hid_diag_enum(uint8_t d,uint8_t stage,uint8_t result)
{if(d<HID_DIAG_DEVICES){s_enum_diag[d][0]=stage;s_enum_diag[d][1]=result;}}

static uint8_t host_diag_source(uint8_t page,uint8_t d,uint8_t iface,uint8_t ep,uint16_t offset,
    uint32_t *generation,uint8_t *data,uint8_t *length)
{
    const clone_source_t *s=clone_source_edit(d);const uint8_t *bytes=0;uint16_t total=0,n;uint8_t number;
    if(!s || !s->generation)return 1;
    *generation=s->generation;*length=0;
    if(page==1u){
        data[0]=s->speed;data[1]=s_devices[d].online;data[2]=(uint8_t)(s->has_mouse|(s->has_keyboard<<1));
        data[3]=HostCtl[d].InterfaceNum;memcpy(data+4,s->data.dev_desc,18);
        data[22]=s_enum_diag[d][0];data[23]=s_enum_diag[d][1];*length=24;return 0;
    }
    if(page==2u){bytes=s->data.cfg_desc;total=s->data.cfg_len;}
    else if(page==3u){
        if(iface>=HostCtl[d].InterfaceNum || iface>=DEF_INTERFACE_NUM_MAX)return 3;
        number=clone_source_iface_number(d,iface);
        if(s->data.mouse_iface_known && number==s->data.mouse_iface){bytes=s->data.rpt_mouse;total=s->data.rpt_mouse_len;}
        else if(s->data.kbd_iface_known && number==s->data.kbd_iface){bytes=s->data.rpt_kbd;total=s->data.rpt_kbd_len;}
        else bytes=clone_get_aux_report_desc(&s->data,number,&total);
    }else if(page==6u){
        host_interface_t *ctx;
        if(iface>=HostCtl[d].InterfaceNum || iface>=DEF_INTERFACE_NUM_MAX || ep>=HostCtl[d].Interface[iface].InEndpNum || ep>=4u)return 1;
        ctx=&s_devices[d].interface[iface];
        data[0]=s_devices[d].online;data[1]=HostCtl[d].Interface[iface].InEndpAddr[ep];
        data[2]=HostCtl[d].Interface[iface].InEndpType[ep];data[3]=HostCtl[d].Interface[iface].InEndpInterval[ep];
        data[4]=s->speed;data[5]=ctx->kind;data[6]=clone_source_iface_number(d,iface);
        data[7]=ctx->kind==HOST_KIND_KEYBOARD?(ctx->keyboard.boot_compatible?1u:(ctx->keyboard.nkro_compatible?2u:0u)):0u;data[8]=ctx->kind==HOST_KIND_MOUSE?ctx->mouse.mouse_report_id:0;data[9]=ctx->kind==HOST_KIND_KEYBOARD?ctx->keyboard.report_id:0;
        data[10]=(uint8_t)HostCtl[d].Interface[iface].InEndpSize[ep];data[11]=(uint8_t)(HostCtl[d].Interface[iface].InEndpSize[ep]>>8);
        data[12]=ctx->kind==HOST_KIND_MOUSE?ctx->mouse.uses_report_id:0;data[13]=ctx->kind==HOST_KIND_KEYBOARD?ctx->keyboard.uses_report_id:0;*length=14;return 0;
    }else return 4;
    if(offset>total)return 3;
    n=(uint16_t)(total-offset);if(n>49u)n=49u;
    data[0]=(uint8_t)total;data[1]=(uint8_t)(total>>8);if(n && bytes)memcpy(data+2,bytes+offset,n);
    *length=(uint8_t)(n+2u);return 0;
}

uint8_t host_hid_read_data(uint8_t port,uint8_t d,uint8_t iface,uint8_t ep,uint8_t *data,uint16_t *length)
{
    clone_source_t *s=clone_source_edit(d);uint32_t begin=runtime_perf_now_us(),period=0;uint8_t result;
    if(s && iface<DEF_INTERFACE_NUM_MAX && ep<4u){
        hid_diag_bind(d,iface,ep,HostCtl[d].Interface[iface].InEndpAddr[ep]);
        period=host_hid_poll_period_us(d,iface,ep);
    }
    result=USBH_GetHidData(port,d,iface,ep,data,length);
    hid_diag_read_result(d,iface,ep,begin,runtime_perf_now_us(),period,result,result==ERR_SUCCESS?*length:0u);
    note_keyboard_transport(d,iface,result);
    return result;
}

static host_interface_t *host_interface(uint8_t device, uint8_t interface)
{
    if (device >= HOST_DEVICE_COUNT || interface >= DEF_INTERFACE_NUM_MAX) { return NULL; }
    return &s_devices[device].interface[interface];
}

static void publish_inputs(void)
{
    uint8_t d, i, k, n = 0u, buttons = 0u, modifiers = 0u, keys[6] = {0}, kbd_bitmap[32] = {0}, gamepad[20]={0}, gamepad_found=0;
    uint16_t code;
    gamepad[1]=20;
    for (d = 0u; d < HOST_DEVICE_COUNT; d++) {
        if (!s_devices[d].online) { continue; }
        for (i = 0u; i < DEF_INTERFACE_NUM_MAX; i++) {
            host_interface_t *ctx = &s_devices[d].interface[i];
            if(ctx->kind==HOST_KIND_GAMEPAD && !gamepad_found){memcpy(gamepad,ctx->gamepad_report,20);gamepad_found=1;}
            if (ctx->kind == HOST_KIND_MOUSE) { buttons |= ctx->buttons; }
            if (ctx->kind != HOST_KIND_KEYBOARD) { continue; }
            modifiers |= ctx->modifiers;
            for (k = 0u; k < 32u; k++) { kbd_bitmap[k] |= ctx->kbd_bitmap[k]; }
            for (k = 0u; k < 6u; k++) {
                uint8_t j, key = ctx->keys[k];
                if (!key) { continue; }
                kbd_bitmap[key >> 3] |= (uint8_t)(1u << (key & 7u));
                for (j = 0u; j < n && keys[j] != key; j++) { }
                if (j == n && n < 6u) { keys[n++] = key; }
            }
        }
    }
    kbd_bitmap[0xE0u >> 3] = modifiers;
    for (code = 4u; code <= 255u && n < 6u; code++) {
        uint8_t j;
        if (code >= 0xE0u && code <= 0xE7u) { continue; }
        if (!(kbd_bitmap[code >> 3] & (1u << (code & 7u)))) { continue; }
        for (j = 0u; j < n && keys[j] != (uint8_t)code; j++) { }
        if (j == n) { keys[n++] = (uint8_t)code; }
    }
    {
    uint32_t irq_state = irq_guard_enter();
    uint8_t async_keys_changed = (uint8_t)(modifiers != g_real.kbd_mod || memcmp(keys, g_real.kbd_keys, 6u) != 0);
    state_real_set_gamepad(gamepad);state_real_set_present(0x04u,gamepad_found);
    if (buttons != g_real.btn_mask) {
        state_real_set_buttons(buttons); dispatch_async_buttons();
    }
    if (async_keys_changed || memcmp(kbd_bitmap, g_real.kbd_bitmap, 32u) != 0) {
        state_real_set_keyboard_nkro(modifiers, keys, kbd_bitmap);
        if (async_keys_changed) { dispatch_async_keys(); }
    }
    irq_guard_leave(irq_state);
    }
}

static void note_keyboard_transport(uint8_t d,uint8_t iface,uint8_t result)
{
    static const uint8_t zero32[32] = {0};
    host_interface_t *ctx=host_interface(d,iface);uint32_t now=state_now_ms();
    if(!ctx || (ctx->kind!=HOST_KIND_KEYBOARD && ctx->kind!=HOST_KIND_GAMEPAD))return;
    /* A healthy held key usually produces NAKs: silence is not a key release. */
    if(result==ERR_SUCCESS || result==0x2Au){ctx->transport_errors=0;return;}
    if(!ctx->transport_errors)ctx->transport_bad_since=now;
    if(ctx->transport_errors<255u)ctx->transport_errors++;
    if(result!=ERR_USB_DISCON && (ctx->transport_errors<3u ||
        (uint32_t)(now-ctx->transport_bad_since)<50u))return;
    if(ctx->kind==HOST_KIND_GAMEPAD){memset(ctx->gamepad_report,0,20);ctx->gamepad_report[1]=20;publish_inputs();return;}
    if(ctx->modifiers || memcmp(ctx->keys,zero32,6u) || memcmp(ctx->kbd_bitmap,zero32,32u)){
        ctx->modifiers=0;memset(ctx->keys,0,sizeof(ctx->keys));memset(ctx->kbd_bitmap,0,sizeof(ctx->kbd_bitmap));
        hid_diag_real_pending(1);publish_inputs();
        link_log("kbd transport lost: release d=%u if=%u result=%02X",(unsigned)d,(unsigned)iface,(unsigned)result);
    }
}

uint8_t host_hid_keyboard_payload_valid(uint8_t d,uint8_t iface,const uint8_t *report,uint16_t len)
{
    host_interface_t *ctx=host_interface(d,iface);
    if(!ctx || ctx->kind!=HOST_KIND_KEYBOARD || !report)return 0;
    return hid_kbd_decode(&ctx->keyboard,report,len,NULL,NULL,NULL,NULL);
}

static void refresh_devices(void)
{
    uint8_t d, i, before = g_real.present;
    s_kbd_present = s_ms_present = 0u;
    for (d = 0u; d < HOST_DEVICE_COUNT; d++) {
        if (!s_devices[d].online) { continue; }
        for (i = 0u; i < DEF_INTERFACE_NUM_MAX; i++) {
            if (s_devices[d].interface[i].kind == HOST_KIND_KEYBOARD) {
                s_kbd_present = 1u; s_kbd_vid = s_devices[d].vid; s_kbd_pid = s_devices[d].pid;
            }
            if (s_devices[d].interface[i].kind == HOST_KIND_MOUSE) {
                s_ms_present = 1u; s_ms_vid = s_devices[d].vid; s_ms_pid = s_devices[d].pid;
            }
        }
    }
    {
    uint32_t irq_state = irq_guard_enter();
    state_real_set_present(0x01u, s_kbd_present);
    state_real_set_present(0x02u, s_ms_present);
    publish_inputs();
    irq_guard_leave(irq_state);
    }
    if (before != g_real.present) { dispatch_async_event(EVT_HOST_DEV, g_real.present); }
}

/* ============================ Per-interface report routing ============================ */

uint8_t host_hid_capture_reports(uint8_t port, uint8_t device, uint8_t ep0_size)
{
    if (device >= HOST_DEVICE_COUNT) return ERR_USB_UNSUPPORT;
    for (uint8_t slot = 0; slot < HostCtl[device].InterfaceNum; ++slot) {
        const uint16_t expected = HostCtl[device].Interface[slot].HidDescLen;
        if (!expected) continue;
        if (expected > CLONE_REPORT_MAX) return DEF_REP_DESCR_GETFAIL;
        const uint8_t iface = clone_source_iface_number(device, slot);
        for (unsigned attempt = 0; ; ++attempt) {
            uint16_t received = expected;
            uint8_t result = HID_GetHidDesr(port, ep0_size, iface, Com_Buf, &received);
            if (result == ERR_SUCCESS && received == expected) break;
            if (result == ERR_USB_DISCON || attempt == 5) return DEF_REP_DESCR_GETFAIL;
        }
        host_hid_on_report_desc(device, slot, Com_Buf, expected);
    }
    host_hid_capture_strings(device, ep0_size);
    return ERR_SUCCESS;
}

void host_hid_on_report_desc(uint8_t device_index, uint8_t interface_index,
                             const uint8_t *desc, uint16_t len)
{
    host_interface_t *ctx = host_interface(device_index, interface_index);
    hid_kbd_layout_t kl;
    uint8_t has_kbd;
    if (ctx == NULL || desc == NULL || len == 0u) { return; }
    memset(ctx, 0, sizeof(*ctx));
    has_kbd = hid_parse_kbd_layout(desc, len, &kl);
    if (has_kbd && kl.boot_compatible) {
        ctx->keyboard = kl;
        ctx->kind = HOST_KIND_KEYBOARD;
    } else if (hid_parse_mouse_map(desc, len, &ctx->mouse)) {
        ctx->kind = HOST_KIND_MOUSE;
        ctx->trace_left = 3u;

        link_log("mouse d=%u if=%u rid=%u bits=%u X@%u/%u Y@%u/%u W@%u/%u",
                 (unsigned)device_index, (unsigned)interface_index,
                 (unsigned)ctx->mouse.mouse_report_id, (unsigned)ctx->mouse.report_bits,
                 (unsigned)ctx->mouse.x.bit_offset, (unsigned)ctx->mouse.x.bit_size,
                 (unsigned)ctx->mouse.y.bit_offset, (unsigned)ctx->mouse.y.bit_size,
                 (unsigned)ctx->mouse.wheel.bit_offset, (unsigned)ctx->mouse.wheel.bit_size);
    } else if (has_kbd && kl.valid) {
        ctx->keyboard = kl;
        ctx->kind = HOST_KIND_KEYBOARD;
        link_log("nkro kbd d=%u if=%u rid=%u bytes=%u segs=%u",
                 (unsigned)device_index, (unsigned)interface_index,
                 (unsigned)ctx->keyboard.report_id, (unsigned)ctx->keyboard.report_bytes,
                 (unsigned)ctx->keyboard.bitmap_count);
    } else if(hid_parse_gamepad_map(desc,len,&ctx->gamepad)){
        ctx->kind=HOST_KIND_GAMEPAD;ctx->gamepad_report[1]=20;
    } else {
        /* Consumer/Vendor and unsupported formats must not become guessed mouse data. */
        link_log("HID ignored d=%u if=%u type=%u desc=%u", (unsigned)device_index,
                 (unsigned)interface_index,
                 (unsigned)HostCtl[device_index].Interface[interface_index].Type, (unsigned)len);
    }
    clone_source_report(device_index,clone_source_iface_number(device_index,interface_index),(uint8_t)(ctx->kind==HOST_KIND_MOUSE?1u:ctx->kind==HOST_KIND_KEYBOARD?2u:0u),desc,len);
    if (s_devices[device_index].online) { refresh_devices(); }
}

static void host_hid_process_packet(uint8_t device_index, uint8_t interface_index,uint8_t endpoint_index,
                        const uint8_t *report, uint16_t len)
{
    host_interface_t *ctx = host_interface(device_index, interface_index);
    uint8_t claimed;
    if (ctx == NULL || report == NULL || !s_devices[device_index].online || endpoint_index>=4u) { return; }
    if (ctx->kind == HOST_KIND_KEYBOARD) {
        const uint8_t is_kbd_id = (uint8_t)(!ctx->keyboard.uses_report_id ||
            (len > 0u && (report[0] == ctx->keyboard.report_id ||
             (ctx->keyboard.alt_nkro_rid != 0u && report[0] == ctx->keyboard.alt_nkro_rid))));
        if (!is_kbd_id) {
            (void)clone_stream_offer(device_index, host_hid_source_generation(),
                HostCtl[device_index].Interface[interface_index].InEndpAddr[endpoint_index],
                0u, report, len);
            hid_diag_parse(device_index, interface_index, endpoint_index, HD_PARSE_OTHER_ID);
            return;
        }
        {
            uint8_t mod = 0u, keys[6] = {0}, bm[32] = {0}, rollover = 0u;
            uint16_t min_len = (ctx->keyboard.uses_report_id && len > 0u &&
                                ctx->keyboard.alt_nkro_rid != 0u && report[0] == ctx->keyboard.alt_nkro_rid)
                             ? ctx->keyboard.alt_nkro_bytes : ctx->keyboard.report_bytes;
            if (!hid_kbd_decode(&ctx->keyboard, report, len, &mod, keys, bm, &rollover)) {
                hid_diag_parse(device_index, interface_index, endpoint_index,
                    len < min_len ? HD_PARSE_SHORT : HD_PARSE_ERROR_RESULT);
                return;
            }
            (void)clone_stream_offer(device_index, host_hid_source_generation(),
                HostCtl[device_index].Interface[interface_index].InEndpAddr[endpoint_index],
                1u, report, len);
            hid_diag_parse(device_index, interface_index, endpoint_index, HD_PARSE_OK);
            if (ctx->modifiers != mod || memcmp(ctx->keys, keys, 6u) != 0 || memcmp(ctx->kbd_bitmap, bm, 32u) != 0) {
                hid_diag_real_pending(1);
                ctx->modifiers = mod;
                memcpy(ctx->keys, keys, 6u);
                memcpy(ctx->kbd_bitmap, bm, 32u);
                publish_inputs();
            }
            return;
        }
    }
    claimed=clone_stream_offer(device_index,host_hid_source_generation(),
        HostCtl[device_index].Interface[interface_index].InEndpAddr[endpoint_index],
        0u,report,len);
    if (ctx->kind == HOST_KIND_MOUSE) {
        int16_t dx, dy; int8_t wheel; uint8_t buttons;
        if (!hid_mouse_decode(&ctx->mouse, report, len, &dx, &dy, &wheel, &buttons)) {
            hid_diag_parse(device_index,interface_index,endpoint_index,
                ctx->mouse.uses_report_id && len && report[0]!=ctx->mouse.mouse_report_id?HD_PARSE_OTHER_ID:HD_PARSE_SHORT);return;
        }
        hid_diag_parse(device_index,interface_index,endpoint_index,HD_PARSE_OK);
        {
            uint32_t irq_state = irq_guard_enter();
            if (!claimed) state_real_add_move(dx, dy, wheel);
            if(dx || dy || wheel || buttons!=ctx->buttons)hid_diag_real_pending(0);
            irq_guard_leave(irq_state);
        }
        if (buttons != ctx->buttons) { ctx->buttons = buttons; publish_inputs(); }
        if (ctx->trace_left && (dx || dy || wheel)) {
            ctx->trace_left--;
            link_log("mouse d=%u if=%u n=%u X=%d Y=%d W=%d", (unsigned)device_index,
                     (unsigned)interface_index, (unsigned)len, (int)dx, (int)dy, (int)wheel);
        }
    }else if(ctx->kind==HOST_KIND_GAMEPAD){
        if(hid_gamepad_decode(&ctx->gamepad,report,len,ctx->gamepad_report)){
            hid_diag_parse(device_index,interface_index,endpoint_index,HD_PARSE_OK);publish_inputs();
        }else hid_diag_parse(device_index,interface_index,endpoint_index,HD_PARSE_SHORT);
    }else hid_diag_parse(device_index,interface_index,endpoint_index,HD_PARSE_UNSUPPORTED);
}

/* ============================ 对外接口 ============================ */

void host_hid_on_packet(uint8_t device,uint8_t iface,uint8_t ep,const uint8_t *report,uint16_t length)
{
    uint32_t begin=runtime_perf_now_us();
    host_hid_process_packet(device,iface,ep,report,length);
    hid_diag_parse_time(device,iface,ep,runtime_perf_now_us()-begin);
}

void host_hid_init(void)
{
    hid_diag_init(host_diag_source);memset(s_enum_diag,0,sizeof(s_enum_diag));
    /* [KM002 对接] 主机栈的端点轮询计时基准：官方 HOST_KM 例程用 TIM3，
     * 10kHz（100µs）一拍，TIM3_IRQHandler 里累加各端点的 InEndpTimeCount。
     * 本固件的 TIM4（1ms 节拍）/TIM5（8K 上报）/TIM2（WCHNET）都不冲突。 */
    host_hid_poll_reset();
    TIM3_Init(124, (uint16_t)(SystemCoreClock / 1000000u - 1u));

    /* USBHS2 = 板上的 USB2 主机口（PB6/PB7 → CH334P HUB → 双 Type-A） */
    USBHS_Host_Init(ENABLE);

    memset(&RootHubDev[DEF_USBHS_PORT_INDEX].bStatus, 0, sizeof(ROOT_HUB_DEVICE));
    memset(&HostCtl[DEF_USBHS_PORT_INDEX * DEF_ONE_USB_SUP_DEV_TOTAL].InterfaceNum, 0,
           DEF_ONE_USB_SUP_DEV_TOTAL * sizeof(HOST_CTL));

    s_kbd_present = 0u;
    s_ms_present  = 0u;
    memset(s_devices, 0, sizeof(s_devices));

    clone_source_reset();

    state_real_set_present(0x01u, 0u);
    state_real_set_present(0x02u, 0u);state_real_set_present(0x04u,0u);

    link_log("host_hid init (USBHS2) 1.20-r4 mixed mouse output, six interfaces, FS compatibility; SPLIT withdrawn");
}

/* 仅重枚举 USBHS2，不能 USBHS_Host_Init(DISABLE)：它会关闭与 USB1 共用的 PLL。
 * R8_UH_CFG.FORCE_FS 是独立的主机速率控制（RM §22.2.2.1）。 */
static void host_fullspeed_fallback(uint8_t usb_port)
{
    uint8_t result;
    uint8_t root_index = (uint8_t)(usb_port * DEF_ONE_USB_SUP_DEV_TOTAL);

    {uint8_t d;for(d=0;d<HOST_DEVICE_COUNT;d++)clone_source_remove(d);}
    link_log("host FS fallback begin");
    RootHubDev[usb_port].bStatus = ROOT_DEV_CONNECTED;
    memset(&HostCtl[root_index], 0, DEF_ONE_USB_SUP_DEV_TOTAL * sizeof(HOST_CTL));
    memset(&RootHubDev[usb_port], 0, sizeof(ROOT_HUB_DEVICE));
    RootHubDev[usb_port].bStatus = ROOT_DEV_CONNECTED;
    RootHubDev[usb_port].DeviceIndex = root_index;
    s_kbd_present = 0u;
    s_ms_present = 0u;
    memset(s_devices, 0, sizeof(s_devices));
    state_real_set_present(0x01u, 0u);
    state_real_set_present(0x02u, 0u);state_real_set_present(0x04u,0u);
    refresh_devices();

    USBHSH->CFG |= USBHS_UH_FORCE_FS;
    safety_feed_watchdog();
    result = USBH_EnumRootDevice(usb_port);
    safety_feed_watchdog();
    RootHubDev[usb_port].bSpeed = USBHSH_CheckRootHubPortSpeed();
    if (result == ERR_SUCCESS && RootHubDev[usb_port].bType == USB_DEV_CLASS_HUB)
    {
        result = USBH_EnumHubDevice(usb_port, RootHubDev[usb_port].bEp0MaxPks);
        safety_feed_watchdog();
    }
    else if (result == ERR_SUCCESS)
    {
        result = ERR_USB_UNKNOWN;
    }
    RootHubDev[usb_port].bStatus = (result == ERR_SUCCESS) ? ROOT_DEV_SUCCESS : ROOT_DEV_FAILED;
    link_log("host FS fallback result=%02X speed=%u ports=%u", (unsigned)result,
             (unsigned)RootHubDev[usb_port].bSpeed, (unsigned)RootHubDev[usb_port].bPortNum);
}

void host_hid_task(void)
{
    uint32_t diag_begin=runtime_perf_now_us();
    static uint8_t last_root_status = 0xFFu;
    static uint8_t last_root_type = 0xFFu;
    /* [KM002 对接] 驱动官方主机栈的状态机：
     * 设备插拔检测 → 根设备枚举 → HID/HUB 进一步枚举 → 按 bInterval 轮询 IN 端点。
     * 拿到的报表由 app_km.c 里插入的钩子回调 host_hid_on_report()，
     * 再经 on_mouse_report()/on_keyboard_report() 写进 state（不做任何过滤）。 */
    /* [KM002 对接] 官方主机栈枚举/轮询里有大量 Delay_Ms 阻塞（一轮可能几百 ms），
     * 所以调用前后都喂狗，给看门狗留足余量（实测教训见 safety.c 的注释）。 */
    safety_feed_watchdog();
    USBH_MainDeal();
    link_poll_fast();
    if(RootHubDev[DEF_USBHS_PORT_INDEX].bStatus==ROOT_DEV_DISCONNECT ||
       RootHubDev[DEF_USBHS_PORT_INDEX].bStatus==ROOT_DEV_FAILED){
        uint8_t d;for(d=0;d<HOST_DEVICE_COUNT;d++)if(s_devices[d].online)host_hid_forget_device(d);
    }
    safety_feed_watchdog();

    if (RootHubDev[DEF_USBHS_PORT_INDEX].bStatus >= ROOT_DEV_SUCCESS)
    {
        RootHubDev[DEF_USBHS_PORT_INDEX].bSpeed = USBHSH_CheckRootHubPortSpeed();
    }

    if (last_root_status != RootHubDev[DEF_USBHS_PORT_INDEX].bStatus ||
        last_root_type != RootHubDev[DEF_USBHS_PORT_INDEX].bType)
    {
        last_root_status = RootHubDev[DEF_USBHS_PORT_INDEX].bStatus;
        last_root_type = RootHubDev[DEF_USBHS_PORT_INDEX].bType;
        link_log("host root status=%u type=%02X ports=%u speed=%u",
                 (unsigned)last_root_status, (unsigned)last_root_type,
                 (unsigned)RootHubDev[DEF_USBHS_PORT_INDEX].bPortNum,
                 (unsigned)RootHubDev[DEF_USBHS_PORT_INDEX].bSpeed);
    }

    /* [KM002 自研补丁] ★ 官方 HOST_KM 只给 HUB 下行口上电，从不枚举下游设备；
     * 而本板的真键鼠接在 CH334P HUB 后面，必须补这两步：
     *   host_hub_task()     —— 端口变化 → 复位 → 枚举下游设备
     *   host_hub_hid_poll() —— 轮询下游 HID 报表（并在 HUB / 设备地址间切换） */
    if (host_hub_task(DEF_USBHS_PORT_INDEX) == HOST_HUB_NEEDS_FULL_SPEED)
    {
        host_fullspeed_fallback(DEF_USBHS_PORT_INDEX);
        hid_diag_host_loop(runtime_perf_now_us()-diag_begin);
        return;
    }
    host_hub_hid_poll(DEF_USBHS_PORT_INDEX);
    host_hid_on_poll();
    safety_feed_watchdog();
    hid_diag_host_loop(runtime_perf_now_us()-diag_begin);

}

void host_hid_get_identity(uint16_t *vid, uint16_t *pid)
{
    /* 设备身份克隆的数据来源：优先用鼠标的 VID/PID（被控机对鼠标身份更敏感），
     * 没有鼠标则用键盘的。 */
    if (s_ms_present)
    {
        *vid = s_ms_vid;
        *pid = s_ms_pid;
    }
    else if (s_kbd_present)
    {
        *vid = s_kbd_vid;
        *pid = s_kbd_pid;
    }
    else
    {
        *vid = DEF_USB_VID;
        *pid = DEF_USB_PID;
    }
}

uint8_t host_hid_present(void)
{
    return g_real.present;
}

/* ============================ 供官方 Host 栈回调 ============================ */

/** 官方栈在完成一个 HID 设备枚举后调用（由本固件在 usb_host_hid.c 里挂上） */
void host_hid_forget_device(uint8_t device_index)
{
    if (device_index >= HOST_DEVICE_COUNT) { return; }
    clone_source_remove(device_index);
    hid_diag_forget(device_index);host_hid_diag_enum(device_index,0,0);
    memset(&s_devices[device_index], 0, sizeof(s_devices[device_index]));
    refresh_devices();
}

void host_hid_on_device(uint8_t device_index, uint8_t online, uint16_t vid, uint16_t pid)
{
    if (device_index >= HOST_DEVICE_COUNT) { return; }
    if (!online) { host_hid_forget_device(device_index); return; }
    clone_source_finish(device_index,1u);
    s_devices[device_index].online = 1u;
    s_devices[device_index].vid = vid; s_devices[device_index].pid = pid;
    refresh_devices();
}

static uint32_t last_host_poll;
void host_hid_on_poll(void){last_host_poll=state_now_ms();state_real_note_alive();}
uint32_t host_hid_last_poll_ms(void){return last_host_poll;}

void host_hid_on_report(uint8_t device,uint8_t iface,const uint8_t *report,uint16_t length)
{host_hid_on_packet(device,iface,0,report,length);}
