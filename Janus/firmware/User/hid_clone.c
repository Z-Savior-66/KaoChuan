/**
 * @file    hid_clone.c
 * @brief   设备身份克隆实现
 *
 * 处理顺序（重要）：
 *     set_device_desc → set_config_desc → set_report_desc → finalize
 * finalize() 才做消毒，因为报表长度必须先把报表描述符收全才知道，
 * 而配置描述符里 HID 项的 wDescriptorLength 要跟它一致。
 */

#include "hid_clone.h"
#include <string.h>

/* ---- USB 描述符类型 ---- */
#define DT_DEVICE       0x01u
#define DT_CONFIG       0x02u
#define DT_STRING       0x03u
#define DT_INTERFACE    0x04u
#define DT_ENDPOINT     0x05u
#define DT_HID          0x21u

/* ---- 接口类 ---- */
#define IF_CLASS_HID    0x03u
#define IF_PROTO_KBD    0x01u
#define IF_PROTO_MOUSE  0x02u

/* ---- 端点属性：位1-0 传输类型，3 = 中断 ---- */
#define EP_TYPE_MASK    0x03u
#define EP_TYPE_INT     0x03u

/* ---- 偏移 ---- */
#define DEV_LEN         18u
#define DEV_OFF_MP0     7u      /* bMaxPacketSize0     */
#define DEV_OFF_VID     8u
#define DEV_OFF_PID     10u
#define DEV_OFF_NCONF   17u     /* bNumConfigurations  */

#define CFG_OFF_TOTAL   2u      /* wTotalLength        */

/* ---- 包长上限/下限 ----
 * ★★ 两个值**不是一回事**，2026-10-15 审计时发现原来混用了一个常量：
 *
 *   OUR_EP0_MAX_PACKET —— 设备描述符里的 bMaxPacketSize0。
 *     高速设备**只允许 8/16/32/64**，必须写 64。
 *     原来写的是 OUR_EP_MAX_PACKET 并注释"我们 EP0 = 64"——
 *     一旦把后者调成 512，(uint8_t)512 会截断成 **0**，
 *     那是一个非法值，被控机会直接不认这个设备。
 *
 *   OUR_EP_MAX_PACKET —— 数据端点（EP1/EP2）的 wMaxPacketSize 上限。
 *     高速中断端点上限 512，与 usb_desc.c 的 DEF_USB_EP1_HS_SIZE 一致
 *     （vendor 也把 UEP1/2_MAX_LEN 设成 512）。 */
#define OUR_EP0_MAX_PACKET  64u
#define OUR_EP_MAX_PACKET   512u

/* 我们自己的键盘/鼠标报表字节数（克隆端点时作为包长下限） */
#define OUR_KBD_REPORT_BYTES   8u
#define OUR_MOUSE_REPORT_BYTES 4u

/* ============================ 小工具 ============================ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static void     wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

/* ============================ 输入 ============================ */

uint8_t clone_set_device_desc(clone_ctx_t *c, const uint8_t *d, uint16_t len)
{
    if (c == NULL || d == NULL || len < DEV_LEN)
    {
        if (c) { c->err = CLONE_ERR_BAD_STRUCT; }
        return 0u;
    }
    if (d[0] != DEV_LEN || d[1] != DT_DEVICE)
    {
        c->err = CLONE_ERR_BAD_STRUCT;
        return 0u;
    }
    memcpy(c->dev_desc, d, DEV_LEN);
    c->vid = rd16(&d[DEV_OFF_VID]);
    c->pid = rd16(&d[DEV_OFF_PID]);
    return 1u;
}

uint8_t clone_set_config_desc(clone_ctx_t *c, const uint8_t *d, uint16_t len)
{
    if (c == NULL || d == NULL)
    {
        if (c) { c->err = CLONE_ERR_BAD_STRUCT; }
        return 0u;
    }
    if (len < 9u || len > CLONE_CFG_MAX || d[1] != DT_CONFIG)
    {
        c->err = (len > CLONE_CFG_MAX) ? CLONE_ERR_TOO_LONG : CLONE_ERR_BAD_STRUCT;
        return 0u;
    }
    /* wTotalLength 必须与实到长度自洽（有些主机只读 wTotalLength，
     * 有些给整块；取两者较小的保守值） */
    {
        uint16_t total = rd16(&d[CFG_OFF_TOTAL]);
        if (total == 0u || total > len) { total = len; }
        if (total > CLONE_CFG_MAX) { c->err = CLONE_ERR_TOO_LONG; return 0u; }
        memcpy(c->cfg_desc, d, total);
        c->cfg_len = total;
    }
    return 1u;
}

uint8_t clone_set_report_desc(clone_ctx_t *c, uint8_t kind,
                              const uint8_t *d, uint16_t len)
{
    uint8_t *dst;

    if (c == NULL || d == NULL || len == 0u) { return 0u; }
    if (len > CLONE_REPORT_MAX) { c->err = CLONE_ERR_TOO_LONG; return 0u; }

    dst = (kind == 2u) ? c->rpt_kbd : c->rpt_mouse;
    memcpy(dst, d, len);

    if (kind == 2u) { c->rpt_kbd_len = len; }
    else            { c->rpt_mouse_len = len; }
    return 1u;
}

/* ============================ 字符串描述符 ============================ */

#define STR_DESC_TYPE   0x03u

uint8_t clone_add_keyboard_iface(clone_ctx_t *c, uint8_t ep,
                                 uint16_t report_len, uint8_t interval)
{
    uint16_t off = 0u;
    uint8_t  max_iface = 0u, have_iface = 0u;
    uint8_t  ep_used = 0u;
    uint16_t base;

    if (c == NULL || c->cfg_len < 9u) { return 0u; }
    if (ep == 0u || ep > 7u) { return 0u; }
    if (report_len == 0u) { return 0u; }
    /* ★ interval == 0 是**有意义的**（保真模式：一个字节都不碰间隔），
     *   所以这里**不能**把它规整成 1 —— 早先那行归一化正好把保真档位吃掉了，
     *   是单元测试把它抓出来的（端点间隔仍然是 1/16，而不是真设备的 10）。 */

    /* 空间：还要塞 25 字节 */
    if ((uint32_t)c->cfg_len + 25u > (uint32_t)CLONE_CFG_MAX) { return 0u; }

    /* 数一遍：现有接口号最大值 / 我们的键盘端点是否已被占用 */
    while ((uint32_t)off + 2u <= (uint32_t)c->cfg_len)
    {
        const uint8_t blen  = c->cfg_desc[off];
        const uint8_t btype = c->cfg_desc[off + 1u];
        if (blen < 2u || (uint32_t)off + blen > (uint32_t)c->cfg_len) { break; }

        if (btype == 0x04u && blen >= 9u)                     /* INTERFACE */
        {
            const uint8_t n = c->cfg_desc[off + 2u];
            if (have_iface == 0u || n > max_iface) { max_iface = n; }
            have_iface = 1u;
        }
        else if (btype == 0x05u && blen >= 7u)                /* ENDPOINT */
        {
            const uint8_t addr = c->cfg_desc[off + 2u];
            /* 只看 IN 方向（我们的键盘端点是 IN） */
            if ((addr & 0x7Fu) == ep && (addr & 0x80u) != 0u) { ep_used = 1u; }
        }
        off = (uint16_t)(off + blen);
    }

    if (ep_used != 0u) { return 0u; }          /* 端点撞了：绝不硬来 */
    if (have_iface == 0u) { return 0u; }       /* 连接口都没有：不是合法的配置 */

    base = c->cfg_len;

    /* ---- 接口描述符（9）---- */
    c->cfg_desc[base + 0u] = 0x09u;                    /* bLength */
    c->cfg_desc[base + 1u] = 0x04u;                    /* INTERFACE */
    c->cfg_desc[base + 2u] = (uint8_t)(max_iface + 1u);/* bInterfaceNumber = 最大+1 */
    c->cfg_desc[base + 3u] = 0x00u;                    /* bAlternateSetting */
    c->cfg_desc[base + 4u] = 0x01u;                    /* bNumEndpoints = 1 */
    c->cfg_desc[base + 5u] = 0x03u;                    /* bInterfaceClass = HID */
    c->cfg_desc[base + 6u] = 0x01u;                    /* bInterfaceSubClass = Boot */
    c->cfg_desc[base + 7u] = 0x01u;                    /* bInterfaceProtocol = Keyboard */
    c->cfg_desc[base + 8u] = 0x00u;                    /* iInterface */

    /* ---- HID 描述符（9）---- */
    c->cfg_desc[base + 9u]  = 0x09u;
    c->cfg_desc[base + 10u] = 0x21u;                   /* HID */
    c->cfg_desc[base + 11u] = 0x11u;                   /* bcdHID 1.11 */
    c->cfg_desc[base + 12u] = 0x01u;
    c->cfg_desc[base + 13u] = 0x00u;                   /* bCountryCode */
    c->cfg_desc[base + 14u] = 0x01u;                   /* bNumDescriptors */
    c->cfg_desc[base + 15u] = 0x22u;                   /* Report */
    c->cfg_desc[base + 16u] = (uint8_t)(report_len & 0xFFu);
    c->cfg_desc[base + 17u] = (uint8_t)(report_len >> 8);

    /* ---- 端点描述符（7）：中断 IN，包长 8（boot 键盘报表就是 8 字节）---- */
    c->cfg_desc[base + 18u] = 0x07u;
    c->cfg_desc[base + 19u] = 0x05u;                   /* ENDPOINT */
    c->cfg_desc[base + 20u] = (uint8_t)(ep | 0x80u);   /* IN */
    c->cfg_desc[base + 21u] = 0x03u;                   /* Interrupt */
    c->cfg_desc[base + 22u] = 0x08u;                   /* wMaxPacketSize = 8 */
    c->cfg_desc[base + 23u] = 0x00u;
    c->cfg_desc[base + 24u] = interval;                /* bInterval */

    c->cfg_len = (uint16_t)(base + 25u);

    /* ---- 配置描述符头：接口数 +1、总长 +25 ---- */
    c->cfg_desc[4] = (uint8_t)(c->cfg_desc[4] + 1u);
    c->cfg_desc[2] = (uint8_t)(c->cfg_len & 0xFFu);
    c->cfg_desc[3] = (uint8_t)(c->cfg_len >> 8);

    /* ---- 记录进端点映射表（arm 列表要用它）---- */
    if (c->ep_count < 8u)
    {
        c->ep[c->ep_count].real_addr = (uint8_t)(ep | 0x80u);
        c->ep[c->ep_count].our_ep    = ep;
        c->ep[c->ep_count].is_in     = 1u;
        c->ep[c->ep_count].usage     = CLONE_USAGE_KBD;
        c->ep[c->ep_count].attr      = 0x03u;
        c->ep[c->ep_count].mps       = 8u;
        c->ep_count++;
    }

    c->has_kbd = 1u;
    c->kbd_iface_injected = (uint8_t)(max_iface + 1u);

    /* ★ 这份克隆里原本没有键盘接口，那么 rpt_kbd 里存的是**另一台设备**（真键盘）的
     *   报表描述符 —— 它不属于这份克隆，留着会被误用（长度/Report ID 都会对不上）。
     *   清掉之后，键盘接口的报表描述符会回退到**我们自带的 boot 键盘描述符**，
     *   与 dev_hid_emit() 实际发出去的 8 字节报表严格一致。 */
    c->rpt_kbd_len = 0u;

    return 1u;
}

static uint8_t iface_usage(const clone_ctx_t *c,uint16_t offset)
{
    const uint8_t *d=c->cfg_desc+offset;
    if(d[5]!=IF_CLASS_HID)return CLONE_USAGE_AUX;
    if(c->mouse_iface_known && d[2]==c->mouse_iface)return CLONE_USAGE_MOUSE;
    if(c->kbd_iface_known && d[2]==c->kbd_iface)return CLONE_USAGE_KBD;
    if(c->report_roles_captured)return CLONE_USAGE_AUX;
    if(d[7]==IF_PROTO_MOUSE)return CLONE_USAGE_MOUSE;
    if(d[7]==IF_PROTO_KBD)return CLONE_USAGE_KBD;
    return CLONE_USAGE_AUX;
}

uint8_t clone_mouse_interval(const clone_ctx_t *c)
{
    uint16_t off = 0u;
    uint8_t  cur_is_mouse = 0u;

    if (c == NULL || c->keep_ep == 0u) { return 0u; }   /* 只在保真模式有意义 */

    while ((uint32_t)off + 2u <= (uint32_t)c->cfg_len)
    {
        const uint8_t blen  = c->cfg_desc[off];
        const uint8_t btype = c->cfg_desc[off + 1u];
        if (blen < 2u || (uint32_t)off + blen > (uint32_t)c->cfg_len) { break; }

        if (btype == 0x04u && blen >= 9u)                 /* INTERFACE */
        {
            cur_is_mouse=(uint8_t)(iface_usage(c,off)==CLONE_USAGE_MOUSE);
        }
        else if (cur_is_mouse != 0u && btype == 0x05u && blen >= 7u &&
                 (c->cfg_desc[off + 3u] & 0x03u) == 0x03u && (c->cfg_desc[off + 2u] & 0x80u) != 0u)
        {
            return c->cfg_desc[off + 6u];                 /* 鼠标接口的 IN 中断端点间隔 */
        }

        off = (uint16_t)(off + blen);
    }
    return 0u;
}

uint8_t clone_primary_interval(const clone_ctx_t *c)
{
    uint16_t off = 0u;
    uint8_t  cur_is_kbd = 0u;
    uint8_t  ms_iv = clone_mouse_interval(c);
    if (ms_iv != 0u) { return ms_iv; }
    if (c == NULL || c->keep_ep == 0u) { return 0u; }

    while ((uint32_t)off + 2u <= (uint32_t)c->cfg_len)
    {
        const uint8_t blen  = c->cfg_desc[off];
        const uint8_t btype = c->cfg_desc[off + 1u];
        if (blen < 2u || (uint32_t)off + blen > (uint32_t)c->cfg_len) { break; }

        if (btype == 0x04u && blen >= 9u)
        {
            cur_is_kbd = (uint8_t)(iface_usage(c, off) == CLONE_USAGE_KBD);
        }
        else if (cur_is_kbd != 0u && btype == 0x05u && blen >= 7u &&
                 (c->cfg_desc[off + 3u] & 0x03u) == 0x03u && (c->cfg_desc[off + 2u] & 0x80u) != 0u)
        {
            return c->cfg_desc[off + 6u];
        }
        off = (uint16_t)(off + blen);
    }
    return 0u;
}

uint8_t clone_ep0_pace_ready(clone_ep0_pacer_t *p, uint32_t job, uint8_t source_speed,
                             uint16_t payload_bytes, uint32_t now_us)
{
    if (p == NULL) { return 1u; }
    if (p->job != job || job == 0u)
    {
        uint32_t wire_us = (source_speed != 2u)
                         ? ((uint32_t)payload_bytes * 2u)
                         : ((uint32_t)payload_bytes / 4u);
        uint32_t jitter  = ((now_us ^ (now_us >> 7) ^ (job * 73u)) & 0x7Fu);
        if (wire_us > 180u) { wire_us = 180u; }
        p->job          = job;
        p->start_us     = now_us;
        p->last_us      = now_us;
        p->target_us    = 320u + wire_us + jitter;
        p->frozen_polls = 0u;
        return 0u;
    }
    if ((uint32_t)(now_us - p->start_us) >= p->target_us) { return 1u; }
    if (now_us == p->last_us)
    {
        if (++p->frozen_polls >= 4u) { return 1u; }
    }
    else
    {
        p->last_us      = now_us;
        p->frozen_polls = 0u;
    }
    return 0u;
}

uint8_t clone_build_arm_list(const clone_ctx_t *c, clone_arm_t *out, uint8_t cap)
{
    uint8_t i, n = 0u;

    if (c == NULL || out == NULL || cap == 0u) { return 0u; }

    for (i = 0u; i < c->ep_count && n < cap; i++)
    {
        const clone_ep_map_t *e = &c->ep[i];

        if (e->our_ep == 0u || e->our_ep > 7u) { continue; }   /* EP0 归厂商栈管 */

        out[n].ep    = e->our_ep;
        out[n].is_in = e->is_in;
        out[n].attr  = e->attr;
        out[n].usage = e->usage;

        /* 包长要落在硬件真的支持的范围里（HS 单端点最多 1024；
         * 辅助端点我们只让它 NAK，不占缓冲） */
        out[n].mps = (e->mps > 1024u) ? 1024u : e->mps;
        if (out[n].mps == 0u) { out[n].mps = 8u; }             /* 0 不合法 */

        /* 同一个端点号只能出现一次（IN/OUT 各算一个方向） */
        {
            uint8_t k, dup = 0u;
            for (k = 0u; k < n; k++)
            {
                if (out[k].ep == out[n].ep && out[k].is_in == out[n].is_in) { dup = 1u; }
            }
            if (dup == 0u) { n++; }
        }
    }

    return n;
}

uint8_t clone_parse_os_vendor_code(const uint8_t *d, uint16_t len)
{
    static const char sig[8] = { 'M', 0, 'S', 0, 'F', 0, 'T', 0 };
    uint8_t i;

    if (d == NULL || len < 18u) { return 0u; }
    if (d[0] != 0x12u || d[1] != 0x03u) { return 0u; }      /* bLength / STRING */

    for (i = 0u; i < 8u; i++)
    {
        if (d[2u + i] != (uint8_t)sig[i]) { return 0u; }
    }
    /* 偏移 10..15 应该是 '1','0','0' 的 UTF-16（"MSFT100" 的后三个字符） */
    if (d[10] != '1' || d[12] != '0' || d[14] != '0') { return 0u; }
    if (d[11] != 0u || d[13] != 0u || d[15] != 0u) { return 0u; }

    return d[16];                                           /* bMS_VendorCode */
}

uint8_t clone_set_os_string(clone_ctx_t *c, const uint8_t *d, uint16_t len)
{
    if (c == NULL || d == NULL || len == 0u || len > CLONE_OS_STR_MAX) { return 0u; }

    memcpy(c->os_str, d, len);
    c->os_str_len     = len;
    c->os_str_present = 1u;
    c->os_vendor_code = clone_parse_os_vendor_code(d, len);

    return 1u;
}

uint8_t clone_set_os_compat(clone_ctx_t *c, const uint8_t *d, uint16_t len)
{
    if (c == NULL || d == NULL || len == 0u || len > CLONE_OS_COMPAT_MAX) { return 0u; }

    memcpy(c->os_compat, d, len);
    c->os_compat_len     = len;
    c->os_compat_present = 1u;

    return 1u;
}

/**
 * @brief 从 0xEE 字符串里取厂商请求码（给 host 侧抓兼容 ID 用）
 * @return 0 = 没有/格式不对
 */
uint8_t clone_get_os_vendor_code(const clone_ctx_t *c)
{
    if (c == NULL || c->os_str_present == 0u) { return 0u; }

    /* 存的时候已经解析过；这里再解析一次，保证"存的串被改过"也能发现 */
    return clone_parse_os_vendor_code(c->os_str, c->os_str_len);
}

uint8_t clone_set_aux_report_desc(clone_ctx_t *c, uint8_t iface,
                                  const uint8_t *d, uint16_t len)
{
    uint8_t i, k;

    if (c == NULL || d == NULL || len == 0u) { return 0u; }

    /* ★ 超上限不存（不能截断：半份报表描述符会让主机按错格式解析，比 STALL 更糟） */
    if (len > CLONE_AUX_RPT_MAX) { return 0u; }

    /* 同一个接口重复喂 → 紧凑池内替换 */
    for (i = 0u; i < CLONE_AUX_RPT_SLOTS; i++)
    {
        if (c->aux_rpt[i].used != 0u && c->aux_rpt[i].iface == iface)
        {
            const uint16_t old_off = c->aux_rpt[i].offset;
            const uint16_t old_len = c->aux_rpt[i].len;
            const uint16_t tail    = (uint16_t)(c->aux_pool_used - (old_off + old_len));
            if ((uint32_t)(c->aux_pool_used - old_len) + len > CLONE_AUX_POOL_MAX) { return 0u; }
            if (tail != 0u)
            {
                memmove(c->aux_pool + old_off, c->aux_pool + old_off + old_len, tail);
            }
            for (k = 0u; k < CLONE_AUX_RPT_SLOTS; k++)
            {
                if (c->aux_rpt[k].used != 0u && c->aux_rpt[k].offset > old_off)
                {
                    c->aux_rpt[k].offset = (uint16_t)(c->aux_rpt[k].offset - old_len);
                }
            }
            c->aux_pool_used = (uint16_t)(c->aux_pool_used - old_len);
            c->aux_rpt[i].offset = c->aux_pool_used;
            c->aux_rpt[i].len    = len;
            memcpy(c->aux_pool + c->aux_pool_used, d, len);
            c->aux_pool_used = (uint16_t)(c->aux_pool_used + len);
            return 1u;
        }
    }

    if (c->aux_rpt_count >= CLONE_AUX_RPT_SLOTS) { return 0u; }
    if ((uint32_t)c->aux_pool_used + len > CLONE_AUX_POOL_MAX) { return 0u; }

    c->aux_rpt[c->aux_rpt_count].used   = 1u;
    c->aux_rpt[c->aux_rpt_count].iface  = iface;
    c->aux_rpt[c->aux_rpt_count].len    = len;
    c->aux_rpt[c->aux_rpt_count].offset = c->aux_pool_used;
    memcpy(c->aux_pool + c->aux_pool_used, d, len);
    c->aux_pool_used = (uint16_t)(c->aux_pool_used + len);
    c->aux_rpt_count++;

    return 1u;
}

const uint8_t *clone_get_aux_report_desc(const clone_ctx_t *c, uint8_t iface,
                                         uint16_t *len)
{
    uint8_t i;

    if (c == NULL) { if (len) { *len = 0u; } return NULL; }

    for (i = 0u; i < CLONE_AUX_RPT_SLOTS; i++)
    {
        if (c->aux_rpt[i].used != 0u && c->aux_rpt[i].iface == iface &&
            (uint32_t)c->aux_rpt[i].offset + c->aux_rpt[i].len <= CLONE_AUX_POOL_MAX)
        {
            if (len) { *len = c->aux_rpt[i].len; }
            return c->aux_pool + c->aux_rpt[i].offset;
        }
    }

    if (len) { *len = 0u; }
    return NULL;
}

static uint16_t string_offset(const clone_strings_t *strings, uint8_t index)
{
    uint16_t offset = 0;
    while (offset < strings->used && strings->bytes[offset] != index)
        offset += 1u + strings->bytes[offset + 1u];
    return offset;
}
uint8_t clone_set_string(clone_ctx_t *c,uint8_t index,const uint8_t *d,uint16_t len)
{
    if (!c || !d || len < 2 || d[1] != STR_DESC_TYPE || d[0] > len ||
        (d[0] & 1u) || d[0] < (index ? 2u : 4u)) return 0;
    clone_strings_t *strings = &c->strings;
    const uint16_t offset = string_offset(strings, index);
    const uint16_t old = offset < strings->used ? 1u + strings->bytes[offset + 1u] : 0;
    const uint16_t size = 1u + d[0];
    if (strings->used - old + size > sizeof(strings->bytes)) return 0;
    memmove(strings->bytes + offset + size, strings->bytes + offset + old,
            strings->used - offset - old);
    strings->bytes[offset] = index;
    memcpy(strings->bytes + offset + 1u, d, size - 1u);
    strings->used = strings->used - old + size;
    return 1;
}
const uint8_t *clone_get_string(const clone_ctx_t *c,uint8_t index,uint16_t *len)
{
    if (len) *len = 0;
    if (!c || !c->valid) return NULL;
    const uint16_t offset = string_offset(&c->strings, index);
    if (offset == c->strings.used) return NULL;
    const uint8_t *descriptor = c->strings.bytes + offset + 1u;
    if (len) *len = descriptor[0];
    return descriptor;
}

const uint8_t *clone_string_for_language(const clone_ctx_t *c, uint8_t index, uint16_t language,
                                         uint16_t *length)
{
    const uint8_t *languages = clone_get_string(c, 0, NULL);
    if (!index && !language) return clone_get_string(c, 0, length);
    if (index && language && languages && language == rd16(languages + 2))
        return clone_get_string(c, index, length);
    if (length) *length = 0;
    return NULL;
}

uint8_t clone_config_string_index(const uint8_t *desc)
{
    switch (desc[1]) {
    case DT_CONFIG:    return desc[0] >= 9u ? desc[6] : 0;
    case DT_INTERFACE: return desc[0] >= 9u ? desc[8] : 0;
    case 0x0Bu:        return desc[0] >= 8u ? desc[7] : 0; /* IAD iFunction */
    default:           return 0;
    }
}

uint8_t clone_check_strings(clone_ctx_t *c)
{
    /* 设备描述符里三个索引：14 iManufacturer / 15 iProduct / 16 iSerialNumber */
    static const uint8_t idx_off[3] = { 14u, 15u, 16u };
    uint8_t i;

    if (c == NULL) { return 0u; }
    c->str_missing_mask = 0u;

    for (i = 0; i < 3u; i++)
    {
        uint8_t idx = c->dev_desc[idx_off[i]];
        if (idx != 0u && string_offset(&c->strings, idx) == c->strings.used)
        {
            c->str_missing_mask |= (uint8_t)(1u << i);
        }
    }
    return (c->str_missing_mask == 0u) ? 1u : 0u;
}

/* ============================ 消毒 ============================ */
uint8_t clone_serial_index(const clone_ctx_t *c)
{
    uint16_t index,offset;uint8_t used;
    for(index=255;index;index--){
        if(index==0xEEu)continue;
        used=(uint8_t)(c->dev_desc[14]==index || c->dev_desc[15]==index);
        for(offset=0;offset+2u<=c->cfg_len;){
            uint8_t n=c->cfg_desc[offset];
            if(n<2 || offset+n>c->cfg_len)break;
            if(clone_config_string_index(c->cfg_desc + offset)==index)used=1;
            offset=(uint16_t)(offset+n);
        }
        if(!used)return (uint8_t)index;
    }
    return 0;
}

/**
 * @brief 遍历配置描述符，重写端点并把映射关系记下来
 * @return 1 成功；0 失败（原因写 c->err）
 *
 * ★ 端点分配策略（本次修订的重点）
 *
 *   真设备的接口分三类：
 *     · HID 鼠标接口  → 映射到我们的 EP2（我们主动发数据）
 *     · HID 键盘接口  → 映射到我们的 EP1（+ EP1 OUT 用于 LED）
 *     · **其他一切**（厂商 0xFF、HID 其它协议、复合功能…）
 *                     → 从**辅助端点池 EP3~EP7** 里分配
 *
 *   为什么要这样：游戏鼠标几乎都是复合设备（HID 鼠标 + 厂商自定义接口）。
 *   旧实现遇到"没地方放的端点"就**整份拒绝克隆**，
 *   结果是**所有游戏鼠标都克隆失败**，回退成假身份 —— 游戏认不出来。
 *
 *   辅助端点我们**不主动收发**：主机来读时会一直拿到 NAK。
 *   这是完全合法的 USB 行为（NAK = "暂时没数据"），主机不会因此枚举失败。
 *   描述符因此和真设备保持了一致，这才是"尽可能多透传"的要点。
 *
 *   只有连辅助池都放不下时才拒绝 —— 那种情况确实做不到忠实克隆。
 */
static uint8_t sanitize_endpoints(clone_ctx_t *c)
{
    uint16_t off = 0;
    uint8_t  cur_usage = CLONE_USAGE_NONE;
    uint8_t  n_if = 0;
    uint8_t  used_mouse = 0, used_kbd = 0, used_kbd_out = 0;

    c->ep_count       = 0;
    c->has_mouse      = 0;
    c->has_kbd        = 0;
    c->aux_in_used    = 0;
    c->aux_out_used   = 0;
    c->vendor_if_count = 0;

    while (off + 2u <= c->cfg_len)
    {
        uint8_t blen  = c->cfg_desc[off];
        uint8_t btype = c->cfg_desc[off + 1u];

        if (blen < 2u) { c->err = CLONE_ERR_BAD_STRUCT; return 0u; }
        if (off + blen > c->cfg_len) { c->err = CLONE_ERR_BAD_STRUCT; return 0u; }

        /* ★★ 端点描述符的 bLength 必须是 7。短了原来会**静默跳过** ——
         *   也就是这个端点会被原样转发出去：地址没被重映射，可能与我们自己的
         *   EP1/EP2 撞号，而且我们从来没为它配过端点 → 被控机轮询一个
         *   "没人应答"的端点。宁可整份拒绝（fail-safe），也不要转发这种描述符。 */
        if (btype == DT_ENDPOINT && blen < 7u) { c->err = CLONE_ERR_BAD_STRUCT; return 0u; }

        if (btype == DT_INTERFACE && blen >= 9u)
        {
            uint8_t cls  = c->cfg_desc[off + 5u];
            uint8_t prot = c->cfg_desc[off + 7u];

            n_if++;
            /* 上限放宽到 8：游戏鼠标常见 3~4 个接口。
             * 真正的约束是端点池，不是接口数。 */
            if (n_if > 8u) { c->err = CLONE_ERR_TOO_MANY_IF; return 0u; }

            cur_usage=iface_usage(c,off);
            if(cur_usage==CLONE_USAGE_MOUSE)c->has_mouse=1;
            else if(cur_usage==CLONE_USAGE_KBD)c->has_kbd=1;
            else c->vendor_if_count++;
        }
        else if (btype == DT_ENDPOINT && blen >= 7u)
        {
            uint8_t  addr  = c->cfg_desc[off + 2u];
            uint8_t  attr  = c->cfg_desc[off + 3u];
            uint16_t mps   = rd16(&c->cfg_desc[off + 4u]);
            uint8_t  is_in = (uint8_t)((addr & 0x80u) ? 1u : 0u);
            uint8_t  our_ep;
            uint8_t  usage;

            if((attr&3u)!=3u && ((attr&3u)!=2u || cur_usage!=CLONE_USAGE_AUX)){c->err=CLONE_ERR_UNSUPPORTED;return 0;}

            /* ★ 保真模式（c->keep_ep，透传模式）：真设备的端点号能用就用它本身。
             *   为什么：透传模式的目标是"被控机看到的和真设备一样"，端点地址是
             *   描述符的一部分 —— 重排就等于改了身份的一部分。
             *   只有"号超出我们控制器范围(1..7)或已被占用"时才退回重映射。 */
            if (c->keep_ep != 0u)
            {
                const uint8_t real_ep = (uint8_t)(addr & 0x7Fu);
                uint8_t k, taken = 0u;

                if (real_ep >= 1u && real_ep <= 7u)
                {
                    for (k = 0u; k < c->ep_count; k++)
                    {
                        if (c->ep[k].our_ep == real_ep && c->ep[k].is_in == is_in) { taken = 1u; }
                    }
                    if (taken == 0u)
                    {
                        our_ep = real_ep;
                        usage  = cur_usage;
                        if (cur_usage == CLONE_USAGE_MOUSE) { used_mouse = 1u; }
                        else if (cur_usage == CLONE_USAGE_KBD && is_in) { used_kbd = 1u; }
                        else if (cur_usage == CLONE_USAGE_KBD) { used_kbd_out = 1u; }
                        goto mps_clamp;       /* 用真设备的号，跳过池分配 */
                    }
                }
                c->err = CLONE_ERR_UNSUPPORTED; return 0u; /* Strict mode cannot preserve this endpoint. */
            }

            if (cur_usage == CLONE_USAGE_MOUSE && is_in && !used_mouse)
            {
                our_ep = CLONE_EP_MOUSE_IN; used_mouse = 1u; usage = CLONE_USAGE_MOUSE;
            }
            else if (cur_usage == CLONE_USAGE_KBD && is_in && !used_kbd)
            {
                our_ep = CLONE_EP_KBD_IN; used_kbd = 1u; usage = CLONE_USAGE_KBD;
            }
            else if (cur_usage == CLONE_USAGE_KBD && !is_in && !used_kbd_out)
            {
                our_ep = CLONE_EP_KBD_OUT; used_kbd_out = 1u; usage = CLONE_USAGE_KBD;
            }
            else
            {
                /* ★ 落到辅助池。
                 * 注意这里也覆盖了"鼠标接口里多出来的第 2 个端点"等情况：
                 * 与其整份拒绝，不如把它当辅助端点声明出去。 */
                if (is_in)
                {
                    if (c->aux_in_used >= CLONE_AUX_EP_COUNT)
                    {
                        c->err = CLONE_ERR_EP_POOL;
                        return 0u;
                    }
                    our_ep = (uint8_t)(CLONE_AUX_EP_FIRST + c->aux_in_used);
                    c->aux_in_used++;
                }
                else
                {
                    if (c->aux_out_used >= CLONE_AUX_EP_COUNT)
                    {
                        c->err = CLONE_ERR_EP_POOL;
                        return 0u;
                    }
                    our_ep = (uint8_t)(CLONE_AUX_EP_FIRST + c->aux_out_used);
                    c->aux_out_used++;
                }
                usage = CLONE_USAGE_AUX;
            }

            /* 重写端点地址（保真模式下 our_ep 就等于真设备的号，写回去是空操作） */
            c->cfg_desc[off + 2u] = (uint8_t)(our_ep | (is_in ? 0x80u : 0x00u));

mps_clamp:
            /* 钳包长：真设备可能报 1024（超过 HS 上限），我们的端点也承受不了。
             * ★ 还要有**下限**：真设备的小端点可能只报 4 字节，而我们往这个
             *   端点发的是 8 字节键盘报表 —— 声明小于实际发送长度是非法的，
             *   被控机会在传输时出错。所以钳到 [我们要发的长度, HS 上限]。
             *
             * ★ 保真模式例外：那里我们**按真设备自己的报表布局**合成数据，
             *   长度天然放得下 —— 改包长反而是改了描述符（不忠实）。
             *   所以保真模式下只压上限（HS 硬件限制），不抬下限。 */
            {
                uint16_t kbd_min = OUR_KBD_REPORT_BYTES;
                if (usage == CLONE_USAGE_KBD && is_in && c->rpt_kbd_len != 0u)
                {
                    hid_kbd_layout_t kl;
                    if (hid_parse_kbd_layout(c->rpt_kbd, c->rpt_kbd_len, &kl) != 0u && kl.valid != 0u &&
                        kl.report_bytes > kbd_min)
                    {
                        kbd_min = kl.report_bytes;
                    }
                }
                uint16_t min_mps = (usage == CLONE_USAGE_KBD)
                                   ? kbd_min
                                   : (usage == CLONE_USAGE_MOUSE ? OUR_MOUSE_REPORT_BYTES : 1u);
                if (!mps || (c->keep_ep && mps > OUR_EP_MAX_PACKET)) { c->err=CLONE_ERR_UNSUPPORTED;return 0u; }
                if ((attr & 3u) == 2u && !c->keep_ep && c->source_speed != 2u) { mps = OUR_EP_MAX_PACKET; }
                if (mps > OUR_EP_MAX_PACKET) { mps = OUR_EP_MAX_PACKET; }
                if (c->keep_ep == 0u && mps < min_mps) { mps = min_mps; }
            }
            wr16(&c->cfg_desc[off + 4u], mps);

            if (c->ep_count >= 8u) { c->err=CLONE_ERR_TOO_MANY_EP;return 0; }
            if (c->ep_count < 8u)
            {
                c->ep[c->ep_count].real_addr = addr;
                c->ep[c->ep_count].our_ep    = our_ep;
                c->ep[c->ep_count].is_in     = is_in;
                c->ep[c->ep_count].usage     = usage;
                c->ep[c->ep_count].attr      = (uint8_t)(attr & 0x03u);
                c->ep[c->ep_count].mps       = mps;      /* 消毒后的值（与描述符一致） */
                c->ep_count++;
            }
        }

        off = (uint16_t)(off + blen);
    }

    /* 至少要有一个我们能主动发数据的方向，否则克隆没意义 */
    if (!used_mouse && !used_kbd)
    {
        c->err = CLONE_ERR_NO_DATA_EP;
        return 0u;
    }
    return 1u;
}

/**
 * @brief 重写所有端点描述符的 bInterval；并修正 HID 项的 wDescriptorLength
 */
static void sanitize_interval_and_report_len(clone_ctx_t *c, uint8_t interval)
{
    uint16_t off = 0;
    uint8_t  cur_usage = 0;

    /* ★ interval == 0 = 保真模式：**一个字节都不改**。
     *   透传模式下输出节奏要跟着真设备走，把 bInterval 改成我们的 8K
     *   就等于告诉被控机"我 125us 发一次"，那就不忠实了。 */
    if (interval == 0u) { return; }

    while (off + 2u <= c->cfg_len)
    {
        uint8_t blen  = c->cfg_desc[off];
        uint8_t btype = c->cfg_desc[off + 1u];

        if (blen < 2u || (uint16_t)(off + blen) > c->cfg_len) { break; }

        if (btype == DT_INTERFACE && blen >= 9u)
        {
            uint8_t cls  = c->cfg_desc[off + 5u];
            uint8_t prot = c->cfg_desc[off + 7u];
            /* ★ 三种取值：1 = 鼠标接口、2 = 键盘接口、3 = 辅助接口（厂商/其它 HID）。
             *   必须把"辅助"显式标出来：以前它是 0，落到下面的 else 里当鼠标处理，
             *   于是**厂商接口的 HID 描述符会被写上我们鼠标的报表长度** ——
             *   那个接口的报表根本不是我们发的那种格式，被控机会按错长度去读。 */
            cur_usage=iface_usage(c,off);
        }
        else if (btype == DT_ENDPOINT && blen >= 7u)
        {
            /* ★ 只改**中断**端点的上报间隔：真设备可能填 0x0A（10ms），
             *   我们要跑 8K 就必须是 1。
             *   非中断端点（批量/等时，例如随鼠标一起来的厂商接口）的
             *   bInterval 语义完全不同，**不能跟着改** ——
             *   那是静默改写非目标字段（2026-10-15 审计）。 */
            uint8_t attr = (uint8_t)(c->cfg_desc[off + 3u] & 0x03u);
            if (attr == 0x03u)                    /* 3 = Interrupt */
            {
                /* ★★ 但我们**只服务**鼠标/键盘那两个端点（EP1/EP2）。
                 *   辅助接口上的中断端点我们是"声明出去但不收发"，
                 *   如果也写成 interval = 1，被控机会**每 125us 来取一次**
                 *   一个永远不会就绪的端点 —— 每秒几千次超时，
                 *   轻则日志刷屏、重则被 xHCI 判为 halt（端点被停用）。
                 *   所以这些端点写到**最大间隔**（bInterval = 16 → 约 4s），
                 *   让它几乎不被碰。 */
                if(cur_usage!=CLONE_USAGE_AUX)c->cfg_desc[off+6u]=interval;
                else if(c->source_speed!=2u){
                    uint32_t ticks=(uint32_t)(c->cfg_desc[off+6u]?c->cfg_desc[off+6u]:1u)*8u;
                    uint8_t encoded=1u;
                    while(encoded<16u && (1u<<encoded)<=ticks){encoded++;}
                    c->cfg_desc[off+6u]=encoded;
                }
            }
        }
        else if (btype == DT_HID && blen >= 9u)
        {
            /* ★ HID 描述符里的 wDescriptorLength 必须等于我们实际转发的
             *   报表描述符长度。不一致 = 枚举期主机读报表时长度错 → 失败。
             *   ★ 只改鼠标/键盘那两个接口：辅助接口的报表我们不转发、
             *     也不该声称它的长度（见上面 cur_usage 的说明）。 */
            uint16_t rlen = 0u;
            if (cur_usage == CLONE_USAGE_KBD)        { rlen = c->rpt_kbd_len; }
            else if (cur_usage == CLONE_USAGE_MOUSE) { rlen = c->rpt_mouse_len; }
            if (rlen != 0u)
            {
                c->cfg_desc[off + 7u] = (uint8_t)(rlen & 0xFFu);
                c->cfg_desc[off + 8u] = (uint8_t)(rlen >> 8);
            }
        }

        off = (uint16_t)(off + blen);
    }
}

uint8_t clone_plan_emit(const clone_ctx_t *c, clone_emit_plan_t *plan)
{
    if (c == NULL || plan == NULL) { return 0u; }

    memset(plan, 0, sizeof(*plan));

    /* 1) 鼠标：真设备给了报表描述符，就必须能解析出有效布局 */
    if (c->rpt_mouse_len != 0u)
    {
        if (hid_parse_mouse_map(c->rpt_mouse, c->rpt_mouse_len, &plan->mouse_map) == 0u ||
            plan->mouse_map.valid == 0u)
        {
            return 0u;
        }
        plan->map_valid = 1u;
    }
    else
    {
        /* 没给鼠标报表描述符 → 我们会转发自带那份（4 字节布局） */
        plan->map_valid = 0u;
    }

    /* 2) 键盘：支持 6KRO Boot 形状与任意磁轴/全键无冲 NKRO 布局按原生格式合成 */
    if (c->rpt_kbd_len != 0u)
    {
        if (hid_parse_kbd_layout(c->rpt_kbd, c->rpt_kbd_len, &plan->kbd_layout) == 0u ||
            plan->kbd_layout.valid == 0u)
        {
            return 0u;      /* 解析不出合法键盘布局 → 强发会出现幽灵按键 */
        }
        plan->kbd_uses_rid     = plan->kbd_layout.uses_report_id;
        plan->kbd_rid          = plan->kbd_layout.report_id;
        plan->kbd_report_bytes = plan->kbd_layout.report_bytes;
    }
    else
    {
        plan->kbd_report_bytes = OUR_KBD_REPORT_BYTES;
    }

    plan->ok = 1u;
    return 1u;
}

uint8_t clone_finalize(clone_ctx_t *c, uint8_t interval, uint8_t serial_idx)
{
    if (c == NULL) { return 0u; }

    c->valid = 0u;
    c->err = CLONE_ERR_NONE;

    if (c->cfg_len < 9u)
    {
        c->err = CLONE_ERR_BAD_STRUCT;
        return 0u;
    }
    /* ★ interval == 0 在这里是**有意义的**：保真模式 = 一个字节都不碰间隔。
     *   原来这行把它归一化成 1，正好把保真档位吃掉 —— 单元测试 [0h] 抓出来的
     *   （真设备 bInterval = 10，消毒后却变成 1/16）。 */

    /* 1) 端点重映射（会改 cfg_desc 里的端点地址与包长） */
    if (!sanitize_endpoints(c)) { return 0u; }

    /* 2) 上报间隔 + 报表长度 */
    sanitize_interval_and_report_len(c, interval);

    /* 3) 设备描述符消毒 */
    if(!c->keep_ep)c->dev_desc[DEV_OFF_MP0]   = (uint8_t)OUR_EP0_MAX_PACKET;  /* 我们 EP0 = 64 */
    c->dev_desc[DEV_OFF_NCONF] = 1u;                           /* 只暴露一套配置 */
    /* 序列号用自己的：两块板子插同一台被控机时不能撞号 */
    if (serial_idx != 0u)
    {
        c->dev_desc[16] = serial_idx;      /* iSerialNumber */
    }

    /* 4) 校验字符串索引是否有缺失（只记录，不算失败） */
    (void)clone_check_strings(c);

    c->valid = 1u;
    return 1u;
}

void clone_fallback(clone_ctx_t *c)
{
    if (c == NULL) { return; }
    memset(c, 0, sizeof(*c));
    c->valid = 0u;
    c->source_speed=2u;
    c->err = CLONE_ERR_NONE;
}

/* ============================ 查询 ============================ */

const char *clone_err_name(uint8_t err)
{
    switch (err)
    {
    case CLONE_ERR_NONE:        return "ok";
    case CLONE_ERR_TOO_LONG:    return "descriptor too long";
    case CLONE_ERR_BAD_STRUCT:  return "malformed descriptor";
    case CLONE_ERR_TOO_MANY_IF: return "too many interfaces";
    case CLONE_ERR_TOO_MANY_EP: return "too many endpoints";
    case CLONE_ERR_NO_DATA_EP:  return "no usable data endpoint";
    case CLONE_ERR_UNSUPPORTED: return "unsupported transfer type";
    case CLONE_ERR_EP_POOL:     return "aux endpoint pool exhausted";
    default:                    return "unknown";
    }
}

uint8_t clone_ep_for_usage(const clone_ctx_t *c, uint8_t usage)
{
    uint8_t i;
    if (c == NULL || !c->valid) { return 0u; }
    for (i = 0; i < c->ep_count; i++)
    {
        if (c->ep[i].usage == usage && c->ep[i].is_in) { return c->ep[i].our_ep; }
    }
    return 0u;
}

uint8_t clone_has_mouse_in(const clone_ctx_t *c)
{
    return (clone_ep_for_usage(c, 1u) != 0u) ? 1u : 0u;
}
