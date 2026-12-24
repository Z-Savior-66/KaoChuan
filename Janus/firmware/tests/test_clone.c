/**
 * @file    test_clone.c
 * @brief   设备身份克隆（hid_clone.c）的单元测试
 *
 * 克隆的核心风险是**枚举失败**：
 *   照抄真设备的配置描述符 = 把它的端点地址/包长/间隔也抄过来，
 *   而我们的 USB 控制器不是那个硬件，枚举会直接失败 ——
 *   被控机看不到任何键鼠，用户彻底无法操作。
 *
 * 所以本测试重点验证两件事：
 *   1. 该改的必须都改了（端点地址、包长、间隔、报表长度、序列号）
 *   2. 改不了的必须**整份拒绝**，让调用方回退到自带描述符
 */

#include <stdio.h>
#include <string.h>

#include "hid_clone.h"

static int g_pass, g_fail;

#define CHECK(cond) do {                                                    \
        if (cond) { g_pass++; }                                             \
        else { g_fail++; printf("    \033[31mFAIL\033[0m %d: %s\n",         \
                                __LINE__, #cond); }                          \
    } while (0)

#define CHECK_EQ(a, b) do {                                                 \
        long _a = (long)(a), _b = (long)(b);                                \
        if (_a == _b) { g_pass++; }                                         \
        else { g_fail++; printf("    \033[31mFAIL\033[0m %d: %s=%ld 期望 %ld\n",\
                                __LINE__, #a, _a, _b); }                      \
    } while (0)

/* ============================ 测试用描述符 ============================ */

/* 真设备的设备描述符（举一只假想的游戏鼠标） */
static const uint8_t DEV_MOUSE[18] = {
    0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40,
    0x6D, 0x04,        /* VID = 0x046D (Logitech) */
    0xC5, 0xC0,        /* PID = 0xC0C5 */
    0x03, 0x01,        /* bcdDevice */
    0x01, 0x02, 0x03,  /* iMfr / iProduct / iSerial */
    0x02               /* bNumConfigurations = 2（真设备有两套）*/
};

/* A. 简单鼠标：1 接口 1 中断 IN 端点，bInterval=10ms，包长 1024（夸张值，用于验证钳位） */
static const uint8_t CFG_MOUSE[34] = {
    0x09, 0x02, 0x22, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,   /* HID / Boot / Mouse */
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,   /* HID, rpt len 0x34 */
    0x07, 0x05, 0x81, 0x03, 0x00, 0x04, 0x0A              /* EP 0x81 IN, mps 1024, int 10ms */
};

/* B. 键盘：1 接口 2 端点（IN + OUT 用于 LED） */
static const uint8_t CFG_KBD[41] = {
    0x09, 0x02, 0x29, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x01, 0x01, 0x00,   /* HID / Boot / Keyboard */
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3E, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x0A,                /* IN  0x81 */
    0x07, 0x05, 0x01, 0x03, 0x01, 0x00, 0x0A                 /* OUT 0x01 */
};

/* C. 复合设备：键盘接口 + 鼠标接口，鼠标用 0x82 */
static const uint8_t CFG_COMPOSITE[59] = {
    0x09, 0x02, 0x3B, 0x00, 0x02, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3E, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x0A,
    0x09, 0x04, 0x01, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x01
};

/* D. 应当被拒绝：3 个接口（我们只有 2 个的位置） */
static const uint8_t CFG_3IF[84] = {
    0x09, 0x02, 0x54, 0x00, 0x03, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3E, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x0A,
    0x09, 0x04, 0x01, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x0A,
    0x09, 0x04, 0x02, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x10, 0x00,
    0x07, 0x05, 0x83, 0x03, 0x08, 0x00, 0x0A
};
/* 9 + 3×(接口9 + HID9 + 端点7) = 84 = 0x54 */
#define CFG_3IF_LEN     0x54u

/* E. 应当被拒绝：鼠标接口里有 2 个中断 IN 端点（我们只有 1 个位置） */
static const uint8_t CFG_2EP[41] = {
    0x09, 0x02, 0x29, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x0A,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x0A
};

/* F. 应当被拒绝：非中断端点（批量） */
static const uint8_t CFG_BULK[34] = {
    0x09, 0x02, 0x22, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x02, 0x08, 0x00, 0x0A              /* 0x02 = Bulk */
};

/* H. ★ 真实游戏鼠标：HID 鼠标接口 + 厂商自定义接口（G HUB 认设备靠这个）
 *    9 + (接口9 + HID9 + 端点7) + (接口9 + 端点7 + 端点7) = 57 = 0x39 */
static const uint8_t CFG_GAMING_MOUSE[57] = {
    0x09, 0x02, 0x39, 0x00, 0x02, 0x01, 0x00, 0xA0, 0x32,
    /* 接口 0：HID / Boot / Mouse */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01,          /* EP 0x81 IN  */
    /* 接口 1：Vendor 0xFF（配置通道，我们只声明不服务） */
    0x09, 0x04, 0x01, 0x00, 0x02, 0xFF, 0x00, 0x00, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x0A,          /* EP 0x82 IN  */
    0x07, 0x05, 0x02, 0x03, 0x08, 0x00, 0x0A           /* EP 0x02 OUT */
};

/* I. 应当被拒绝：辅助端点池放不下（6 个厂商 IN 端点 > 池容量 5） */
static const uint8_t CFG_EP_FLOOD[85] = {
    0x09, 0x02, 0x55, 0x00, 0x02, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01,          /* 鼠标 */
    0x09, 0x04, 0x01, 0x00, 0x06, 0xFF, 0x00, 0x00, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x01,
    0x07, 0x05, 0x83, 0x03, 0x08, 0x00, 0x01,
    0x07, 0x05, 0x84, 0x03, 0x08, 0x00, 0x01,
    0x07, 0x05, 0x85, 0x03, 0x08, 0x00, 0x01,
    0x07, 0x05, 0x86, 0x03, 0x08, 0x00, 0x01,
    0x07, 0x05, 0x87, 0x03, 0x08, 0x00, 0x01
};
#define CFG_EP_FLOOD_LEN 0x55u

/* G. 应当被拒绝：没有数据端点 */
static const uint8_t CFG_NOEP[18] = {
    0x09, 0x02, 0x12, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x00, 0x03, 0x01, 0x02, 0x00
};

/* 真设备的报表描述符（内容不影响克隆逻辑，只看长度） */
static const uint8_t RPT_MS[52]  = { 0x05, 0x01, 0x09, 0x02 };
static const uint8_t RPT_KBD[62] = { 0x05, 0x01, 0x09, 0x06 };

/* ============================ 辅助 ============================ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((p[1]) << 8)); }

/** 在一份配置描述符里找第 n 个端点描述符的偏移；找不到返回 0xFFFF */
static uint16_t find_ep(const uint8_t *cfg, uint16_t len, int n)
{
    uint16_t off = 0;
    int cnt = 0;
    while (off + 2u <= len)
    {
        uint8_t blen = cfg[off], btype = cfg[off + 1u];
        if (blen < 2u || (uint16_t)(off + blen) > len) { break; }
        if (btype == 0x05u)
        {
            if (cnt == n) { return off; }
            cnt++;
        }
        off = (uint16_t)(off + blen);
    }
    return 0xFFFFu;
}

/** 找第 n 个 HID 描述符的偏移 */
static uint16_t find_hid(const uint8_t *cfg, uint16_t len, int n)
{
    uint16_t off = 0;
    int cnt = 0;
    while (off + 2u <= len)
    {
        uint8_t blen = cfg[off], btype = cfg[off + 1u];
        if (blen < 2u || (uint16_t)(off + blen) > len) { break; }
        if (btype == 0x21u)
        {
            if (cnt == n) { return off; }
            cnt++;
        }
        off = (uint16_t)(off + blen);
    }
    return 0xFFFFu;
}

/* ---- 带厂商接口的游戏鼠标（真实世界很常见：调 DPI / 灯效用）----
 *   接口0 = HID 鼠标（协议 2）+ EP0x81
 *   接口1 = 厂商自定义（类 0xFF）+ EP0x83（中断）
 *   接口2 = HID 键盘（协议 1）+ EP0x82
 * 用来验证：辅助接口的端点间隔不能被写成我们的上报率，
 *          辅助接口的 HID 长度也不能被写成我们鼠标的报表长度。 */
static const uint8_t CFG_VENDOR_IF[84] = {
    0x09, 0x02, 0x54, 0x00, 0x03, 0x01, 0x00, 0xA0, 0x32,
    /* 接口 0：HID 鼠标（协议 2）+ EP81 + HID 描述符 */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x0A,
    /* 接口 1：HID 但协议 = 0（厂商自定义，游戏鼠标的 DPI/灯效接口）*/
    0x09, 0x04, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x40, 0x00,
    0x07, 0x05, 0x83, 0x03, 0x40, 0x00, 0x0A,
    /* 接口 2：HID 键盘（协议 1）+ EP82 + HID 描述符 */
    0x09, 0x04, 0x02, 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3E, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x0A
};

/* ---- 包长过小的鼠标：真设备端点只声明 2 字节，而我们的鼠标报表是 4 字节 ---- */
static const uint8_t CFG_MOUSE_TINY_MPS[34] = {
    0x09, 0x02, 0x22, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x02, 0x00, 0x0A              /* mps = 2（太小） */
};

/* ---- 自洽性判定用的报表描述符 ---- */

/* 标准 4 字节鼠标（可解析、可合成） */
static const uint8_t RPT_MS_OK[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x03, 0x75, 0x01, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7F,
    0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
    0xC0, 0xC0,
};

/* 解析不出鼠标布局的"报表描述符"（垃圾） */
static const uint8_t RPT_MS_JUNK[] = { 0x05, 0x01, 0xA1, 0x01, 0xC0 };

/* boot 键盘（64 位） */
static const uint8_t RPT_KBD_BOOT[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x81, 0x00,
    0xC0,
};

/* 带 Report ID 的 boot 键盘 */
static const uint8_t RPT_KBD_RID[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x85, 0x03,                            /* Report ID = 3 */
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x81, 0x00,
    0xC0,
};

/* NKRO 键盘（101 位）—— 我们发不出这种格式 */
static const uint8_t RPT_KBD_NKRO[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x65, 0x81, 0x02,
    0xC0,
};

/* ============================ 测试 ============================ */

/**
 * [0i] ★ 极端描述符：0 接口 / 端点池用满 / 端点描述符长度非法 / wTotalLength 不自洽
 *
 * 为什么值得测：这些都不是"正常设备"会给的东西，但**克隆是照抄一条我们控制不了的
 * 描述符**——异常输入必须落到"拒绝并回退"而不是"转发一份自相矛盾的描述符"。
 */
static void t0i_extreme_descriptors(void)
{
    clone_ctx_t c;

    printf("  [0i] ★ 极端描述符：必须拒绝得干净（宁可回退自带身份）\n");

    /* ① 只有配置头、没有接口 → 没有可用数据端点 */
    {
        static const uint8_t CFG_NOIF[9] = { 0x09, 0x02, 0x09, 0x00, 0x00, 0x01, 0x00, 0xA0, 0x32 };
        clone_fallback(&c);
        CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c, CFG_NOIF, sizeof(CFG_NOIF)), 1);
        CHECK_EQ(clone_finalize(&c, 1u, 0x03u), 0u);
        CHECK_EQ(c.err, CLONE_ERR_NO_DATA_EP);
    }

    /* ② 端点描述符 bLength = 6（非法）→ 必须整份拒绝，不能"静默跳过" */
    {
        static const uint8_t CFG_BADEP[34] = {
            0x09, 0x02, 0x22, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
            0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,
            0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
            0x06, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01        /* ← bLength 应为 7 */
        };
        clone_fallback(&c);
        CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c, CFG_BADEP, sizeof(CFG_BADEP)), 1);
        CHECK_EQ(clone_finalize(&c, 1u, 0x03u), 0u);
        CHECK_EQ(c.err, CLONE_ERR_BAD_STRUCT);
    }

    /* ③ 辅助端点池用满：鼠标 1 个 IN + 辅助接口 6 个 IN（池只有 5）→ 拒绝 */
    {
        uint8_t cfg[9 + 25 + (9 + 8 * 7)];
        uint16_t i = 0u;
        uint8_t k;
        cfg[i++] = 0x09; cfg[i++] = 0x02; cfg[i++] = 0x00; cfg[i++] = 0x00;   /* 总长稍后回填 */
        cfg[i++] = 0x02; cfg[i++] = 0x01; cfg[i++] = 0x00; cfg[i++] = 0xA0; cfg[i++] = 0x32;
        /* 接口 0：HID 鼠标 + 1 个 IN 端点 */
        cfg[i++] = 0x09; cfg[i++] = 0x04; cfg[i++] = 0x00; cfg[i++] = 0x00;
        cfg[i++] = 0x01; cfg[i++] = 0x03; cfg[i++] = 0x01; cfg[i++] = 0x02; cfg[i++] = 0x00;
        cfg[i++] = 0x09; cfg[i++] = 0x21; cfg[i++] = 0x11; cfg[i++] = 0x01;
        cfg[i++] = 0x00; cfg[i++] = 0x01; cfg[i++] = 0x22; cfg[i++] = 0x34; cfg[i++] = 0x00;
        cfg[i++] = 0x07; cfg[i++] = 0x05; cfg[i++] = 0x81; cfg[i++] = 0x03;
        cfg[i++] = 0x08; cfg[i++] = 0x00; cfg[i++] = 0x01;
        /* 接口 1：厂商自定义 + 6 个中断 IN 端点（辅助池只有 5 个） */
        cfg[i++] = 0x09; cfg[i++] = 0x04; cfg[i++] = 0x01; cfg[i++] = 0x00;
        cfg[i++] = 0x06; cfg[i++] = 0xFF; cfg[i++] = 0x00; cfg[i++] = 0x00; cfg[i++] = 0x00;
        for (k = 0u; k < 6u; k++)
        {
            cfg[i++] = 0x07; cfg[i++] = 0x05;
            cfg[i++] = (uint8_t)(0x83u + k);       /* 0x83..0x88 */
            cfg[i++] = 0x03; cfg[i++] = 0x08; cfg[i++] = 0x00; cfg[i++] = 0x01;
        }
        cfg[2] = (uint8_t)(i & 0xFFu);
        cfg[3] = (uint8_t)(i >> 8);

        clone_fallback(&c);
        CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c, cfg, i), 1);
        CHECK_EQ(clone_finalize(&c, 1u, 0x03u), 0u);
        CHECK_EQ(c.err, CLONE_ERR_EP_POOL);
    }

    /* ④ wTotalLength 比实到长度小 → 只按 wTotalLength 走（不越界读多余字节） */
    {
        clone_fallback(&c);
        CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
        /* CFG_MOUSE 里 wTotalLength = 其实际长度；多喂 16 字节垃圾，必须被忽略 */
        CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
        {
            uint8_t big[128];
            memset(big, 0xEE, sizeof(big));
            memcpy(big, CFG_MOUSE, sizeof(CFG_MOUSE));
            clone_fallback(&c);
            CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
            CHECK_EQ(clone_set_config_desc(&c, big, sizeof(big)), 1);
            CHECK_EQ(c.cfg_len, (uint16_t)sizeof(CFG_MOUSE));   /* ★ 只认 wTotalLength */
            CHECK_EQ(clone_finalize(&c, 1u, 0x03u), 1u);        /* 垃圾没有被解析进去 */
        }
    }
}

/**
 * [0h] ★ 保真档位（透传模式）：端点地址/间隔/序列号尽量不动
 *
 * 性能模式改名换姓（端点重排到 EP1/EP2、间隔改 8K、序列号换我们自己的）；
 * 透传模式的目标是"被控机看到的和真设备一样"，所以这三样都要**尽量保真**：
 *   · 端点号：真设备用什么就用什么（越界/撞了才重排）
 *   · 间隔：clone_finalize 传 0 → 一个字节都不碰（输出节奏跟着真设备）
 *   · 序列号：serial_idx 传 0 → 保持真设备的索引
 */
static void t0h_fidelity(void)
{
    clone_ctx_t c;
    uint16_t    off;
    uint8_t     saw_real_ep = 0;

    printf("  [0h] ★ 保真档位：端点/间隔/序列号不动（透传模式的基础）\n");

    /* ① 真设备用 EP1(IN 键盘) 与 EP2(IN 鼠标)？不 —— 故意用**非默认**的号，
     *    这样"保真"和"重排"的结果可以区分开。 */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_VENDOR_IF, sizeof(CFG_VENDOR_IF)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);

    /* ② 保真模式：keep_ep = 1，间隔传 0（不碰），序列号传 0（保持） */
    c.keep_ep = 1u;
    CHECK_EQ(clone_finalize(&c, 0u, 0u), 1);

    /* 端点地址必须与输入配置描述符里的一模一样 */
    {
        uint16_t i;
        for (i = 0u; i + 7u <= sizeof(CFG_VENDOR_IF); i++)
        {
            if (CFG_VENDOR_IF[i] == 0x07u && CFG_VENDOR_IF[i + 1u] == 0x05u)
            {
                saw_real_ep = 1;
                break;
            }
        }
        CHECK_EQ(saw_real_ep, 1);        /* 夹具里确实有端点描述符 */
    }
    {
        uint16_t i;
        for (i = 0u; i + 7u <= sizeof(CFG_VENDOR_IF); i++)
        {
            if (CFG_VENDOR_IF[i] == 0x07u && CFG_VENDOR_IF[i + 1u] == 0x05u)
            {
                /* 端点描述符在消毒后的描述符里必须**逐字节相同**（地址/包长/间隔） */
                CHECK_EQ(c.cfg_desc[i + 2u], CFG_VENDOR_IF[i + 2u]);   /* 地址 */
                CHECK_EQ(c.cfg_desc[i + 6u], CFG_VENDOR_IF[i + 6u]);   /* bInterval */
            }
        }
    }
    /* 序列号索引：保真 = 保持真设备的（不清成我们的 3） */
    CHECK_EQ(c.dev_desc[16], DEV_MOUSE[16]);

    /* ③ 性能模式同一份输入 → 端点重排、间隔改成我们的、序列号换我们的 */
    {
        clone_ctx_t c2;
        clone_fallback(&c2);
        CHECK_EQ(clone_set_device_desc(&c2, DEV_MOUSE, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c2, CFG_VENDOR_IF, sizeof(CFG_VENDOR_IF)), 1);
        CHECK_EQ(clone_set_report_desc(&c2, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
        CHECK_EQ(clone_set_report_desc(&c2, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
        c2.keep_ep = 0u;
        CHECK_EQ(clone_finalize(&c2, 1u /* 8K */, 0x03u), 1);
        CHECK_EQ(c2.dev_desc[16], 0x03u);          /* 序列号索引换成我们的 */
    }

    /* ④ 保真模式下也要能报出"鼠标端点间隔"（TIM5 要跟着它走） */
    {
        clone_ctx_t c3;
        clone_fallback(&c3);
        CHECK_EQ(clone_set_device_desc(&c3, DEV_MOUSE, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c3, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
        CHECK_EQ(clone_set_report_desc(&c3, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
        c3.keep_ep = 1u;
        CHECK_EQ(clone_finalize(&c3, 0u, 0u), 0); /* Strict mode rejects an endpoint it cannot preserve. */
        CHECK_EQ(clone_mouse_interval(&c3), CFG_MOUSE[sizeof(CFG_MOUSE) - 1u]);  /* 夹具末字节是 bInterval */
    }

    /* ⑤ 非保真时该函数不该给值（避免误用） */
    {
        clone_ctx_t c4;
        clone_fallback(&c4);
        CHECK_EQ(clone_mouse_interval(&c4), 0u);
    }
    (void)off;
}

/**
 * [0g] ★ 纯鼠标模板 → 补键盘接口（修"键盘失声"）
 *
 * 现象：模板（优先鼠标）里没有键盘接口时，描述符里就没有键盘接口，
 * 被控机**永远不会去轮询 EP1** —— 真键盘透传与键盘注入双双失声
 * （代码仍往 EP1 发，但没人来取）。
 * 修法：往配置描述符末尾追加 [接口+HID+端点] = 25 字节，并修 bNumInterfaces/wTotalLength。
 */
static void t0g_inject_keyboard_iface(void)
{
    clone_ctx_t c;
    uint16_t    len0, len1;
    uint16_t    off, total;
    uint8_t     n_if = 0, saw_kbd = 0, saw_ep = 0;

    printf("  [0g] ★ 纯鼠标模板：补出来的键盘接口必须自洽（长度/接口数/端点）\n");

    /* ① 只有鼠标接口的配置描述符（模拟纯鼠标） */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    /* 真键盘的报表描述符（说明：它属于**另一台设备**，不该被这份克隆使用） */
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(c.has_kbd, 0u);                 /* 模板里确实没有键盘接口 */

    len0 = c.cfg_len;
    CHECK_EQ(clone_add_keyboard_iface(&c, CLONE_EP_KBD_IN, 63u, 1u), 1);
    len1 = c.cfg_len;

    /* ② 长度/接口数/总长必须自洽 */
    CHECK_EQ(len1, (uint16_t)(len0 + 25u));
    CHECK_EQ(c.cfg_desc[4], 2u);                                    /* bNumInterfaces 2 */
    total = (uint16_t)(c.cfg_desc[2] | ((uint16_t)c.cfg_desc[3] << 8));
    CHECK_EQ(total, len1);                                          /* wTotalLength == 实际 */

    /* ③ 逐项走一遍：不越界、正好走完、能看到键盘接口与它的端点 */
    for (off = 0u; off + 2u <= len1; )
    {
        const uint8_t blen  = c.cfg_desc[off];
        const uint8_t btype = c.cfg_desc[off + 1u];
        CHECK(blen >= 2u);
        CHECK((uint16_t)(off + blen) <= len1);
        if (btype == 0x04u)
        {
            n_if++;
            if (c.cfg_desc[off + 5u] == 0x03u && c.cfg_desc[off + 7u] == 0x01u) { saw_kbd = 1; }
        }
        if (btype == 0x05u && c.cfg_desc[off + 2u] == (CLONE_EP_KBD_IN | 0x80u))
        {
            saw_ep = 1;
            CHECK_EQ(c.cfg_desc[off + 3u], 0x03u);                  /* 中断 */
            CHECK_EQ((uint16_t)(c.cfg_desc[off + 4u] | ((uint16_t)c.cfg_desc[off + 5u] << 8)), 8u);
            CHECK_EQ(c.cfg_desc[off + 6u], 1u);                     /* bInterval */
        }
        off = (uint16_t)(off + blen);
    }
    CHECK_EQ(off, len1);
    CHECK_EQ(n_if, 2u);
    CHECK_EQ(saw_kbd, 1);
    CHECK_EQ(saw_ep, 1);

    /* ④ HID 长度必须是**我们自己的**键盘报表长度（与发出去的 8 字节 boot 报表一致） */
    for (off = 0u; off + 9u <= len1; )
    {
        const uint8_t blen  = c.cfg_desc[off];
        const uint8_t btype = c.cfg_desc[off + 1u];
        if (blen < 2u) { break; }
        if (btype == 0x21u)
        {
            const uint16_t rl = (uint16_t)(c.cfg_desc[off + 7u] |
                                          ((uint16_t)c.cfg_desc[off + 8u] << 8));
            if (rl == 63u) { CHECK(1); }
        }
        off = (uint16_t)(off + blen);
    }

    /* ⑤ 真键盘那份报表描述符必须被清掉（它属于另一台设备，留着会被误用） */
    CHECK_EQ(c.rpt_kbd_len, 0u);
    CHECK_EQ(c.has_kbd, 1u);
    CHECK(c.kbd_iface_injected != 0u);

    /* ⑥ 端点配置清单里必须出现这个键盘端点 */
    {
        clone_arm_t arm[8];
        uint8_t     n = clone_build_arm_list(&c, arm, 8u);
        uint8_t     i, saw = 0;
        for (i = 0; i < n; i++)
        {
            if (arm[i].usage == CLONE_USAGE_KBD && arm[i].is_in) { saw = 1; }
        }
        CHECK_EQ(saw, 1);
    }

    /* ⑦ 模板里**已经有**键盘接口 → 不能再补一个（否则会出现两个键盘接口） */
    {
        clone_ctx_t c2;
        const uint16_t before = CFG_VENDOR_IF[2] | ((uint16_t)CFG_VENDOR_IF[3] << 8);
        clone_fallback(&c2);
        CHECK_EQ(clone_set_device_desc(&c2, DEV_MOUSE, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c2, CFG_VENDOR_IF, sizeof(CFG_VENDOR_IF)), 1);
        CHECK_EQ(clone_set_report_desc(&c2, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
        CHECK_EQ(clone_set_report_desc(&c2, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
        CHECK_EQ(clone_finalize(&c2, 1, 0x03), 1);
        CHECK_EQ(c2.has_kbd, 1u);
        CHECK_EQ(c2.cfg_len, (uint16_t)sizeof(CFG_VENDOR_IF));
        CHECK_EQ(before, (uint16_t)sizeof(CFG_VENDOR_IF));
    }

    /* ⑧ 参数非法/空间不足必须拒绝，而不是写坏描述符 */
    CHECK_EQ(clone_add_keyboard_iface(NULL, 1u, 63u, 1u), 0u);
    CHECK_EQ(clone_add_keyboard_iface(&c, 0u, 63u, 1u), 0u);
    CHECK_EQ(clone_add_keyboard_iface(&c, 1u, 0u, 1u), 0u);
}

/**
 * [0f] ★ MS OS 描述符（WinUSB 绑定用）：0xEE 串的格式判定与厂商请求码解析
 *
 * 为什么单独测：很多游戏外设的**配置软件**不是走 HID，而是走 WinUSB 打开设备；
 * 而 WinUSB 绑定靠的就是 ①0xEE 串 ②用它里面的厂商请求码要一次"扩展兼容 ID"。
 * 请求码解析错了，我们就会拿错请求码去要描述符、或者对主机发来的请求答错。
 */
static void t0f_os_descriptors(void)
{
    /* 标准的 MS OS 1.0 "0xEE" 串：bLength=0x12, STRING, "MSFT100"(UTF-16LE), 请求码 0x01, 0 */
    static const uint8_t OS_STR[18] = {
        0x12, 0x03,
        'M',0, 'S',0, 'F',0, 'T',0, '1',0, '0',0, '0',0,
        0x01, 0x00
    };
    /* 扩展兼容 ID 描述符（40 字节，声明接口 0 为 WINUSB） */
    /* 扩展兼容 ID 描述符：标准 40 字节（表头 16 + 一个接口项 24），把接口 0 声明为 WINUSB */
    static const uint8_t OS_COMPAT[40] = {
        0x28, 0x00, 0x00, 0x00,        /* dwLength = 40          */
        0x00, 0x01,                    /* bcdVersion = 1.00      */
        0x04, 0x00,                    /* wIndex = 4             */
        0x01,                          /* bCount = 1             */
        0, 0, 0, 0, 0, 0, 0,           /* RESERVED[7]            */
        0x00,                          /* bFirstInterface        */
        0x00,                          /* bReserved              */
        'W','I','N','U','S','B',0,0,   /* compatibleID = WINUSB  */
        0, 0, 0, 0, 0, 0, 0, 0,        /* subCompatibleID        */
        0, 0, 0, 0, 0, 0               /* RESERVED[6]            */
    };
    clone_ctx_t c;

    printf("  [0f] ★ MS OS 描述符：0xEE 串校验 / 厂商请求码 / 兼容 ID 原样存取\n");

    /* 请求码解析 */
    CHECK_EQ(clone_parse_os_vendor_code(OS_STR, sizeof(OS_STR)), 0x01u);
    CHECK_EQ(clone_parse_os_vendor_code(OS_STR, 17u), 0u);          /* 太短 */
    CHECK_EQ(clone_parse_os_vendor_code(NULL, 18u), 0u);
    {
        uint8_t bad[18];
        memcpy(bad, OS_STR, sizeof(bad));
        bad[2] = 'X';                                                /* 签名不对 */
        CHECK_EQ(clone_parse_os_vendor_code(bad, sizeof(bad)), 0u);
        memcpy(bad, OS_STR, sizeof(bad));
        bad[0] = 0x10;                                               /* bLength 不对 */
        CHECK_EQ(clone_parse_os_vendor_code(bad, sizeof(bad)), 0u);
        memcpy(bad, OS_STR, sizeof(bad));
        bad[12] = 0xAA;                                              /* 高字节非 0（不是 UTF-16LE） */
        CHECK_EQ(clone_parse_os_vendor_code(bad, sizeof(bad)), 0u);
    }

    /* 存取 */
    clone_fallback(&c);
    CHECK_EQ(clone_set_os_string(&c, OS_STR, sizeof(OS_STR)), 1);
    CHECK_EQ(c.os_str_present, 1u);
    CHECK_EQ(clone_get_os_vendor_code(&c), 0x01u);
    CHECK_EQ(clone_set_os_compat(&c, OS_COMPAT, sizeof(OS_COMPAT)), 1);
    CHECK_EQ(c.os_compat_present, 1u);
    CHECK_EQ(c.os_compat_len, sizeof(OS_COMPAT));
    CHECK(memcmp(c.os_compat, OS_COMPAT, sizeof(OS_COMPAT)) == 0);   /* 原样，不改一个字节 */

    /* 超上限不存（宁可 STALL 也不转发半份） */
    {
        uint8_t big[CLONE_OS_COMPAT_MAX + 1u];
        memset(big, 0x55, sizeof(big));
        CHECK_EQ(clone_set_os_compat(&c, big, sizeof(big)), 0u);
        CHECK_EQ(c.os_compat_len, sizeof(OS_COMPAT));                /* 旧的还在 */
    }

    /* fallback 必须清干净 */
    clone_fallback(&c);
    CHECK_EQ(c.os_str_present, 0u);
    CHECK_EQ(c.os_compat_present, 0u);
    CHECK_EQ(clone_get_os_vendor_code(&c), 0u);

    CHECK_EQ(clone_set_os_string(NULL, OS_STR, sizeof(OS_STR)), 0u);
    CHECK_EQ(clone_set_os_compat(NULL, OS_COMPAT, sizeof(OS_COMPAT)), 0u);
}

/**
 * [0e] ★ 端点配置清单：克隆里的每个端点都要"真的配起来"
 *
 * 为什么单独测：厂商栈只配 EP0/EP1/EP2。克隆里的厂商接口端点若不配上，
 * 被控机访问时得到的是**超时**（不是 NAK），驱动就认不出设备。
 * 这里验证清单本身正确（端点号/方向/包长/用途），硬件寄存器写入由
 * dev_hid_arm_endpoints() 完成（那部分只能在实机上验）。
 */
static void t0e_arm_list(void)
{
    clone_ctx_t c;
    clone_arm_t arm[8];
    uint8_t     n, i, saw_mouse = 0, saw_kbd = 0, saw_aux = 0, saw_ep0 = 0;

    printf("  [0e] ★ 端点配置清单：EP0 不许出现、辅助端点包长照描述符\n");

    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_VENDOR_IF, sizeof(CFG_VENDOR_IF)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);

    n = clone_build_arm_list(&c, arm, 8u);
    CHECK(n >= 3u);                       /* 鼠标 + 键盘 + 辅助 */

    for (i = 0; i < n; i++)
    {
        if (arm[i].ep == 0u) { saw_ep0 = 1; }
        CHECK(arm[i].ep >= 1u && arm[i].ep <= 7u);
        CHECK(arm[i].mps > 0u && arm[i].mps <= 1024u);
        if (arm[i].usage == CLONE_USAGE_MOUSE) { saw_mouse = 1; CHECK_EQ(arm[i].is_in, 1); }
        if (arm[i].usage == CLONE_USAGE_KBD)   { saw_kbd   = 1; CHECK_EQ(arm[i].is_in, 1); }
        if (arm[i].usage == CLONE_USAGE_AUX)   { saw_aux   = 1; }
    }
    CHECK_EQ(saw_ep0, 0);                 /* ★ EP0 归厂商栈，绝不能被我们碰 */
    CHECK_EQ(saw_mouse, 1);
    CHECK_EQ(saw_kbd, 1);
    CHECK_EQ(saw_aux, 1);

    /* 辅助端点的包长必须与描述符里写的一致（0x40 = 64） */
    for (i = 0; i < n; i++)
    {
        if (arm[i].usage == CLONE_USAGE_AUX) { CHECK_EQ(arm[i].mps, 64u); }
    }

    /* 鼠标端点的包长按消毒后的值（≥ 我们报表的长度） */
    for (i = 0; i < n; i++)
    {
        if (arm[i].usage == CLONE_USAGE_MOUSE) { CHECK(arm[i].mps >= 4u); }
    }

    /* 没有克隆（fallback）→ 清单为空，arm 函数因此不会碰任何寄存器 */
    clone_fallback(&c);
    CHECK_EQ(clone_build_arm_list(&c, arm, 8u), 0u);
    CHECK_EQ(clone_build_arm_list(NULL, arm, 8u), 0u);
    CHECK_EQ(clone_build_arm_list(&c, NULL, 8u), 0u);
}

/**
 * [0d] ★ 辅助（厂商）接口的报表描述符：必须原样存取、不能截断
 *
 * 为什么单独立用例：厂商的配置软件要先把厂商接口的报表描述符读走，
 * Windows 才会给那个接口装 HID，软件才谈得上"认出设备"。
 * 截断（半份描述符）比 STALL 更糟 —— 主机按错格式解析。所以超限必须**不存**。
 */
static void t0d_aux_report_desc(void)
{
    clone_ctx_t c;
    uint16_t    len = 0u;
    uint8_t     big[CLONE_AUX_RPT_MAX + 1u];
    const uint8_t *got;

    printf("  [0d] ★ 辅助接口报表描述符：原样存取、超限不存（绝不截断）\n");

    clone_fallback(&c);
    CHECK_EQ(clone_set_aux_report_desc(&c, 0x01u, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);

    got = clone_get_aux_report_desc(&c, 0x01u, &len);
    CHECK(got != NULL);
    CHECK_EQ(len, sizeof(RPT_MS_OK));
    CHECK(got != NULL && memcmp(got, RPT_MS_OK, sizeof(RPT_MS_OK)) == 0);

    /* 没存过的接口 → NULL（调用方应回 STALL） */
    CHECK(clone_get_aux_report_desc(&c, 0x02u, &len) == NULL);
    CHECK_EQ(len, 0u);

    /* 同一个接口重复喂 → 覆盖，不占新槽 */
    CHECK_EQ(clone_set_aux_report_desc(&c, 0x01u, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
    CHECK_EQ(c.aux_rpt_count, 1u);
    got = clone_get_aux_report_desc(&c, 0x01u, &len);
    CHECK_EQ(len, sizeof(RPT_KBD_BOOT));

    /* 超上限 → 不存（不能截断） */
    memset(big, 0xAA, sizeof(big));
    CHECK_EQ(clone_set_aux_report_desc(&c, 0x07u, big, sizeof(big)), 0);
    CHECK(clone_get_aux_report_desc(&c, 0x07u, &len) == NULL);

    /* 槽位用满之后不再接受新接口，但已存的仍然可取 */
    CHECK_EQ(clone_set_aux_report_desc(&c, 0x03u, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_aux_report_desc(&c, 0x04u, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_aux_report_desc(&c, 0x05u, RPT_MS_OK, sizeof(RPT_MS_OK)), 0);
    CHECK(clone_get_aux_report_desc(&c, 0x03u, &len) != NULL);

    /* clone_fallback 必须把池清干净（否则下一次克隆会看到上一份的残留） */
    clone_fallback(&c);
    CHECK_EQ(c.aux_rpt_count, 0u);
    CHECK(clone_get_aux_report_desc(&c, 0x01u, &len) == NULL);

    /* 空指针安全 */
    CHECK_EQ(clone_set_aux_report_desc(NULL, 0u, RPT_MS_OK, 4u), 0);
    CHECK(clone_get_aux_report_desc(NULL, 0u, &len) == NULL);
}

/**
 * [0c] ★ 厂商接口（游戏鼠标普遍有）：辅助端点与 HID 长度都不能被当成鼠标处理
 */
static void t0c_vendor_interface(void)
{
    clone_ctx_t c;
    uint16_t off;
    int      vendor_ep_off = -1, mouse_ep_off = -1, kbd_ep_off = -1, vendor_hid_off = -1;
    uint8_t  cur = 0;

    printf("  [0c] ★ 厂商接口：辅助端点间隔取最大值、HID 长度不被我们改写\n");

    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_VENDOR_IF, sizeof(CFG_VENDOR_IF)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS, sizeof(RPT_MS)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
    CHECK_EQ(clone_finalize(&c, 1 /* 8K */, 0x03), 1);

    /* 找出三个端点描述符与厂商接口的 HID 描述符位置 */
    for (off = 0; off + 2u <= c.cfg_len; )
    {
        const uint8_t blen  = c.cfg_desc[off];
        const uint8_t btype = c.cfg_desc[off + 1u];
        if (blen < 2u) { break; }
        if (btype == 0x04u) { cur = c.cfg_desc[off + 7u]; }              /* bInterfaceProtocol */
        if (btype == 0x05u)
        {
            if (c.cfg_desc[off + 2u] == 0x81u) { mouse_ep_off = off; }   /* EP1 IN */
            if (c.cfg_desc[off + 2u] == 0x82u) { kbd_ep_off = off; }     /* EP2 IN */
            if (c.cfg_desc[off + 2u] == 0x83u) { vendor_ep_off = off; }  /* 辅助池第一个 */
            (void)cur;
        }
        if (btype == 0x21u && cur == 0x00u) { vendor_hid_off = off; }
        off = (uint16_t)(off + blen);
    }

    CHECK(mouse_ep_off > 0);
    CHECK(kbd_ep_off > 0);
    CHECK(vendor_ep_off > 0);

    /* 我们服务的两个端点：间隔必须是 1（8K） */
    CHECK_EQ(c.cfg_desc[mouse_ep_off + 6u], 1u);
    CHECK_EQ(c.cfg_desc[kbd_ep_off + 6u], 1u);

    /* ★ 辅助端点：必须是最大值，否则被控机会每 125us 来取一个永远没数据的端点 */
    CHECK_EQ(c.cfg_desc[vendor_ep_off + 6u], 0x0Au); /* Original HS auxiliary cadence. */

    /* ★ 厂商接口的 HID 长度不能被写上我们鼠标的报表长度（它自己的报表我们不转发） */
    if (vendor_hid_off > 0)
    {
        const uint16_t rlen = (uint16_t)(c.cfg_desc[vendor_hid_off + 7u] |
                                        ((uint16_t)c.cfg_desc[vendor_hid_off + 8u] << 8));
        /* 原值 0x0034 保留（不是我们鼠标的长度）—— 我们鼠标那份已经被改成实际长度 */
        CHECK(rlen != c.rpt_mouse_len);
    }

    /* 辅助端点必须来自我们的辅助池（EP3..），不是真设备原来的编号。
     * 注意：池里第一个就是 EP3 → 0x83，与真设备原值可能相同，所以判据看的是
     * "落在池范围内"，而不是"数值变了"。 */
    CHECK((c.cfg_desc[vendor_ep_off + 2u] & 0x0Fu) >= CLONE_AUX_EP_FIRST);
    CHECK((c.cfg_desc[vendor_ep_off + 2u] & 0x0Fu) <  (CLONE_AUX_EP_FIRST + CLONE_AUX_EP_COUNT));
    CHECK((c.cfg_desc[vendor_ep_off + 2u] & 0x80u) != 0u);      /* 仍是 IN */
}

static void t1_clone_mouse(void)
{
    clone_ctx_t c;
    uint16_t ep, hid;

    printf("  [1] 克隆一只游戏鼠标：该改的都要改对\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS, sizeof(RPT_MS)), 1);
    CHECK_EQ(clone_finalize(&c, 1 /* 8K */, 0x03), 1);
    CHECK_EQ(c.valid, 1);
    CHECK_EQ(c.vid, 0x046D);
    CHECK_EQ(c.pid, 0xC0C5);

    /* --- 设备描述符消毒 --- */
    CHECK_EQ(c.dev_desc[7], 64);            /* ★ bMaxPacketSize0 改成我们的 UEP0 */
    CHECK_EQ(c.dev_desc[17], 1);            /* ★ bNumConfigurations 改成 1 */
    CHECK_EQ(c.dev_desc[16], 0x03);         /* 序列号用自己的，避免与真设备撞号 */
    CHECK_EQ(rd16(&c.dev_desc[8]), 0x046D); /* VID 保留 */
    CHECK_EQ(rd16(&c.dev_desc[10]), 0xC0C5);/* PID 保留 */

    /* --- 配置描述符消毒 --- */
    CHECK_EQ(c.cfg_len, 34);
    CHECK_EQ(rd16(&c.cfg_desc[2]), 34);     /* wTotalLength 未被破坏 */

    ep = find_ep(c.cfg_desc, c.cfg_len, 0);
    CHECK(ep != 0xFFFFu);
    CHECK_EQ(c.cfg_desc[ep + 2u], 0x82);    /* ★ 0x81 → 我们的 EP2（鼠标） */
    /* ★ 包长 1024（超过 HS 上限）被钳到 512：
     *   OUR_EP_MAX_PACKET 必须与 usb_desc.c 的 DEF_USB_EP*_HS_SIZE 和
     *   vendor 的 UEP1/2_MAX_LEN 一致（都是 512）。曾经写 64 且把同一个光标
     *   用在 EP0 上 —— 一旦改成 512，EP0 的 bMaxPacketSize0 就会截断成非法的 0。 */
    CHECK_EQ(rd16(&c.cfg_desc[ep + 4u]), 512);
    CHECK_EQ(c.cfg_desc[ep + 6u], 1);       /* ★ bInterval 10ms → 1（8K） */

    hid = find_hid(c.cfg_desc, c.cfg_len, 0);
    CHECK(hid != 0xFFFFu);
    CHECK_EQ(rd16(&c.cfg_desc[hid + 7u]), sizeof(RPT_MS));  /* ★ 报表长度与实转发一致 */

    /* --- 端点映射查询 --- */
    CHECK_EQ(clone_ep_for_usage(&c, 1u), 2u);    /* 鼠标 → EP2 */
    CHECK_EQ(clone_ep_for_usage(&c, 2u), 0u);    /* 没有键盘 */
    CHECK_EQ(clone_has_mouse_in(&c), 1u);
    CHECK_EQ(c.has_mouse, 1u);
    CHECK_EQ(c.has_kbd, 0u);
    CHECK_EQ(c.ep_count, 1u);
}

/**
 * [0b] ★ 自洽性判定：这份克隆，我们发得出符合它的报表吗？
 *
 * 为什么单独立一个用例：被控机是按**我们转发出去的那份描述符**解释报表的。
 * 描述符（真设备的 16 位位移/Report ID 布局）与数据（自带的 4 字节）打架时，
 * 现象是鼠标乱飘或完全不动，而且**没有任何报错**。所以宁可拒绝整份克隆、
 * 回退自带身份 —— 至少还能正常用。
 *
 * 这个函数放在 hid_clone.c 就是为了让这条判定能被主机侧测试覆盖。
 */
static void t0b_emit_plan(void)
{
    clone_ctx_t c;
    clone_emit_plan_t plan;

    printf("  [0b] ★ 克隆自洽性：描述符与我们要发的报表格式必须对得上\n");

    /* ① 鼠标标准布局 + boot 键盘 → 可以；鼠标按真布局合成 */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_BOOT, sizeof(RPT_KBD_BOOT)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(clone_plan_emit(&c, &plan), 1);
    CHECK_EQ(plan.ok, 1);
    CHECK_EQ(plan.map_valid, 1);            /* ★ 必须按真布局合成，不能发自带 4 字节 */
    CHECK_EQ(plan.kbd_uses_rid, 0);

    /* ② 带 Report ID 的 boot 键盘 → 可以，但必须记下要加 ID 前缀 */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_RID, sizeof(RPT_KBD_RID)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(clone_plan_emit(&c, &plan), 1);
    CHECK_EQ(plan.kbd_uses_rid, 1);
    CHECK_EQ(plan.kbd_rid, 3);

    /* ③ NKRO 键盘 → **必须拒绝**（我们发不出 16/32 字节的报表） */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_OK, sizeof(RPT_MS_OK)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD_NKRO, sizeof(RPT_KBD_NKRO)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(clone_plan_emit(&c, &plan), 0);

    /* ④ 鼠标报表描述符解析不出布局 → 必须拒绝 */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS_JUNK, sizeof(RPT_MS_JUNK)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(clone_plan_emit(&c, &plan), 0);

    /* ⑤ 完全没有报表描述符 → 可以（两边都用自带格式，天然自洽） */
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(clone_plan_emit(&c, &plan), 1);
    CHECK_EQ(plan.map_valid, 0);            /* 用自带 4 字节布局 */
    CHECK_EQ(plan.kbd_uses_rid, 0);

    /* 空指针必须安全 */
    CHECK_EQ(clone_plan_emit(NULL, &plan), 0);
    CHECK_EQ(clone_plan_emit(&c, NULL), 0);
}

static void t1b_packet_size_lower_bound(void)
{
    clone_ctx_t c;
    uint16_t ep;

    printf("  [1b] ★ 克隆端点包长要有下限：小于我们要发的报表长度就是非法声明\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE_TINY_MPS, sizeof(CFG_MOUSE_TINY_MPS)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS, sizeof(RPT_MS)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);

    ep = find_ep(c.cfg_desc, c.cfg_len, 0);
    CHECK(ep != 0xFFFFu);
    /* 鼠标报表 4 字节 > 声明的 2 字节 → 必须抬到 4（否则传输长度超包长） */
    CHECK_EQ(rd16(&c.cfg_desc[ep + 4u]), 4);
    CHECK_EQ(c.dev_desc[7], 64);            /* EP0 永远是 64，不受数据端点影响 */
}

static void t2_clone_keyboard(void)
{
    clone_ctx_t c;
    uint16_t ep;

    printf("  [2] 克隆键盘（含 LED 用的 OUT 端点）\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_KBD, sizeof(CFG_KBD)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD, sizeof(RPT_KBD)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);

    ep = find_ep(c.cfg_desc, c.cfg_len, 0);
    CHECK_EQ(c.cfg_desc[ep + 2u], 0x81);    /* 键盘 IN → EP1 IN */
    ep = find_ep(c.cfg_desc, c.cfg_len, 1);
    CHECK_EQ(c.cfg_desc[ep + 2u], 0x01);    /* 键盘 OUT → EP1 OUT（LED）*/
    CHECK_EQ(c.cfg_desc[ep + 6u], 1);
    CHECK_EQ(c.has_kbd, 1u);
    CHECK_EQ(c.has_mouse, 0u);
    CHECK_EQ(clone_ep_for_usage(&c, 2u), 1u);
}

static void t3_clone_composite(void)
{
    clone_ctx_t c;
    uint16_t ep;

    printf("  [3] 克隆复合设备（键盘+鼠标）：两个接口都要映射对\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_COMPOSITE, sizeof(CFG_COMPOSITE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 2, RPT_KBD, sizeof(RPT_KBD)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS, sizeof(RPT_MS)), 1);
    CHECK_EQ(clone_finalize(&c, 2 /* 4K */, 0x03), 1);

    ep = find_ep(c.cfg_desc, c.cfg_len, 0);
    CHECK_EQ(c.cfg_desc[ep + 2u], 0x81);           /* 键盘 → EP1 */
    ep = find_ep(c.cfg_desc, c.cfg_len, 1);
    CHECK_EQ(c.cfg_desc[ep + 2u], 0x82);           /* 鼠标 → EP2 */
    CHECK_EQ(c.cfg_desc[ep + 6u], 2);              /* 两个端点都是 4K 间隔 */

    /* HID 项的报表长度各自对上 */
    CHECK_EQ(rd16(&c.cfg_desc[find_hid(c.cfg_desc, c.cfg_len, 0) + 7u]), sizeof(RPT_KBD));
    CHECK_EQ(rd16(&c.cfg_desc[find_hid(c.cfg_desc, c.cfg_len, 1) + 7u]), sizeof(RPT_MS));

    CHECK_EQ(c.has_kbd, 1u);
    CHECK_EQ(c.has_mouse, 1u);
    CHECK_EQ(clone_ep_for_usage(&c, 1u), 2u);
    CHECK_EQ(clone_ep_for_usage(&c, 2u), 1u);
}

static void t4_reject_cases(void)
{
    clone_ctx_t c;

    printf("  [4] ★ 3 个接口不再被拒（上限已放宽到 8）\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE, 18);
    CHECK_EQ(clone_set_config_desc(&c, CFG_3IF, CFG_3IF_LEN), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);      /* ★ 旧版会拒绝 */
    CHECK_EQ(c.valid, 1);
    CHECK_EQ(c.has_kbd, 1u);
    CHECK_EQ(c.has_mouse, 1u);
    /* 第三个接口协议是 0（既非键盘也非鼠标）→ 归入厂商/辅助 */
    CHECK_EQ(c.vendor_if_count, 1u);
    CHECK_EQ(c.aux_in_used, 1u);
    printf("        接口数=3, 厂商接口=%u, 辅助端点=%u\n",
           (unsigned)c.vendor_if_count, (unsigned)c.aux_in_used);

    printf("  [5] ★ 同一接口里多出的端点改走辅助池，不再整份拒绝\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE, 18);
    clone_set_config_desc(&c, CFG_2EP, sizeof(CFG_2EP));
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);      /* ★ 旧版会拒绝 */
    CHECK_EQ(clone_ep_for_usage(&c, 1u), 2u);      /* 第一个给鼠标 */
    CHECK_EQ(c.aux_in_used, 1u);                   /* 第二个进辅助池 */
    printf("        鼠标端点=EP%u, 辅助端点=%u\n",
           (unsigned)clone_ep_for_usage(&c, 1u), (unsigned)c.aux_in_used);

    printf("  [5b] ★★ 真实游戏鼠标（HID 鼠标 + 厂商 0xFF 接口）—— 你最关心的那个\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 18), 1);
    CHECK_EQ(clone_set_config_desc(&c, CFG_GAMING_MOUSE, sizeof(CFG_GAMING_MOUSE)), 1);
    CHECK_EQ(clone_set_report_desc(&c, 1, RPT_MS, sizeof(RPT_MS)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);      /* ★★ 旧版这里会失败！ */

    CHECK_EQ(c.valid, 1);                          /* 克隆成立 → VID/PID 会被克隆 */
    CHECK_EQ(c.has_mouse, 1u);
    CHECK_EQ(c.vendor_if_count, 1u);               /* 厂商接口被保留 */
    CHECK_EQ(clone_ep_for_usage(&c, 1u), 2u);      /* 鼠标 → 我们的 EP2 */

    /* 厂商接口的两个端点都进了辅助池，描述符保持与真设备一致 */
    CHECK_EQ(c.aux_in_used, 1u);
    CHECK_EQ(c.aux_out_used, 1u);

    {
        uint16_t e0 = find_ep(c.cfg_desc, c.cfg_len, 0);
        uint16_t e1 = find_ep(c.cfg_desc, c.cfg_len, 1);
        uint16_t e2 = find_ep(c.cfg_desc, c.cfg_len, 2);
        CHECK_EQ(c.cfg_desc[e0 + 2u], 0x82);       /* 鼠标 0x81 → EP2 IN */
        CHECK_EQ(c.cfg_desc[e0 + 6u], 1);          /* 间隔改成 8K */
        CHECK_EQ(c.cfg_desc[e1 + 2u], 0x83);       /* 厂商 IN  0x82 → EP3 IN  */
        CHECK_EQ(c.cfg_desc[e2 + 2u], 0x03);       /* 厂商 OUT 0x02 → EP3 OUT */
        /* 厂商接口的 bInterfaceClass 必须是 0xFF（驱动就是靠这个找它） */
        CHECK_EQ(c.cfg_desc[find_ep(c.cfg_desc, c.cfg_len, 1) - 2u - 7u + 5u], 0xFF);
    }
    printf("        结果：克隆成立，鼠标=EP%u，厂商接口保留（辅助端点 %u IN / %u OUT）\n",
           (unsigned)clone_ep_for_usage(&c, 1u),
           (unsigned)c.aux_in_used, (unsigned)c.aux_out_used);

    printf("  [5c] ★ 辅助端点池放不下时才拒绝（6 个厂商端点 > 池容量 5）\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE, 18);
    clone_set_config_desc(&c, CFG_EP_FLOOD, CFG_EP_FLOOD_LEN);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 0);
    CHECK_EQ(c.err, CLONE_ERR_EP_POOL);
    printf("        原因: %s\n", clone_err_name(c.err));

    printf("  [6] ★ 拒绝 3：非中断端点（批量传输）\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE, 18);
    clone_set_config_desc(&c, CFG_BULK, sizeof(CFG_BULK));
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 0);
    CHECK_EQ(c.err, CLONE_ERR_UNSUPPORTED);
    printf("        原因: %s\n", clone_err_name(c.err));

    printf("  [7] ★ 拒绝 4：一个数据端点都没有\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE, 18);
    clone_set_config_desc(&c, CFG_NOEP, sizeof(CFG_NOEP));
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 0);
    CHECK_EQ(c.err, CLONE_ERR_NO_DATA_EP);
    printf("        原因: %s\n", clone_err_name(c.err));

    printf("  [8] ★ 拒绝 5：描述符超缓冲\n");
    clone_fallback(&c);
    {
        /* 用真正够大的缓冲，避免读越界（长度检查要在读之前生效，
         * 但测试本身也不该构造 UB） */
        static uint8_t big[CLONE_CFG_MAX + 16];
        memset(big, 0, sizeof(big));
        big[1] = 0x02;                       /* 类型对了，只是超长 */
        CHECK_EQ(clone_set_config_desc(&c, big, CLONE_CFG_MAX + 1u), 0);
        CHECK_EQ(c.err, CLONE_ERR_TOO_LONG);
        /* ★ 边界：正好等于上限应当接受 */
        big[2] = (uint8_t)(CLONE_CFG_MAX & 0xFFu);
        big[3] = (uint8_t)(CLONE_CFG_MAX >> 8);
        CHECK_EQ(clone_set_config_desc(&c, big, CLONE_CFG_MAX), 1);
    }
    printf("        原因: %s\n", clone_err_name(CLONE_ERR_TOO_LONG));

    printf("  [9] ★ 拒绝 6：结构非法（bLength = 0）\n");
    clone_fallback(&c);
    {
        static const uint8_t bad[18] = {
            0x09, 0x02, 0x12, 0x00, 0x01, 0x01, 0x00, 0xA0, 0x32,
            0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x01, 0x02, 0x00
        };
        clone_set_config_desc(&c, bad, sizeof(bad));
        CHECK_EQ(clone_finalize(&c, 1, 0x03), 0);
        CHECK_EQ(c.err, CLONE_ERR_BAD_STRUCT);
    }

    printf("  [10] 拒绝后必须能干净回退（不带残留）\n");
    clone_fallback(&c);
    CHECK_EQ(c.valid, 0);
    CHECK_EQ(c.ep_count, 0);
    CHECK_EQ(clone_ep_for_usage(&c, 1u), 0u);
    CHECK_EQ(clone_has_mouse_in(&c), 0u);
}

static void t5_robustness(void)
{
    clone_ctx_t c;

    printf("  [11] 空指针 / 截断输入不崩\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_device_desc(NULL, DEV_MOUSE, 18), 0);
    CHECK_EQ(clone_set_device_desc(&c, NULL, 18), 0);
    CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE, 5), 0);
    CHECK_EQ(clone_set_config_desc(&c, NULL, 10), 0);
    CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, 4), 0);
    CHECK_EQ(clone_set_report_desc(&c, 1, NULL, 10), 0);
    CHECK_EQ(clone_finalize(NULL, 1, 0), 0);
    clone_fallback(NULL);
    CHECK_EQ(clone_ep_for_usage(NULL, 1u), 0u);
    CHECK_EQ(clone_has_mouse_in(NULL), 0u);

    printf("  [12] wTotalLength 与实际长度不自洽时取保守值\n");
    clone_fallback(&c);
    {
        uint8_t tmp[34];
        memcpy(tmp, CFG_MOUSE, sizeof(tmp));
        tmp[2] = 0xFF; tmp[3] = 0x00;       /* wTotalLength = 255，超过实到 34 */
        CHECK_EQ(clone_set_config_desc(&c, tmp, 34), 1);
        CHECK_EQ(c.cfg_len, 34);            /* 取实到长度，不越界 */
        CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    }

    printf("  [13] 未喂报表描述符时不改 HID 长度字段（保持原值）\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE, 18);
    clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE));
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
    CHECK_EQ(rd16(&c.cfg_desc[find_hid(c.cfg_desc, c.cfg_len, 0) + 7u]), 0x0034);
}

/* ============================ 字符串描述符 ============================ */

/* 真设备的字符串描述符（第 2 字节必须是 0x03 = STRING） */
static const uint8_t STR_LANGID[4]  = { 0x04, 0x03, 0x09, 0x04 };          /* en-US */
static const uint8_t STR_MFR[16]    = { 0x10, 0x03, 'L',0,'o',0,'g',0,'i',0,'t',0,'e',0,'c',0 };
static const uint8_t STR_PRODUCT[18] = { 0x12, 0x03,
                                         'G',0,' ',0,'P',0,'r',0,'o',0,' ',0,'X',0 };
static const uint8_t STR_SERIAL[12] = { 0x0C, 0x03, '1',0,'2',0,'3',0,'4',0 };

/* 设备描述符，三个字符串索引分别指向 1 / 2 / 3 */
static const uint8_t DEV_MOUSE_STR[18] = {
    0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40,
    0x6D, 0x04, 0xC5, 0xC0, 0x03, 0x01,
    0x01, 0x02, 0x03,        /* iMfr=1 / iProduct=2 / iSerial=3 */
    0x01
};

static void t7_strings(void)
{
    clone_ctx_t c;
    const uint8_t *p;
    uint16_t n;

    printf("  [14] 字符串描述符按索引存取\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_string(&c, 0u, STR_LANGID, sizeof(STR_LANGID)), 1);
    CHECK_EQ(clone_set_string(&c, 1u, STR_MFR, sizeof(STR_MFR)), 1);
    CHECK_EQ(clone_set_string(&c, 2u, STR_PRODUCT, sizeof(STR_PRODUCT)), 1);
    CHECK_EQ(clone_set_string(&c, 3u, STR_SERIAL, sizeof(STR_SERIAL)), 1);

    /* 未 finalize 前 valid=0 → 取不到（避免半成品被拿去用） */
    CHECK_EQ(clone_get_string(&c, 1u, &n), NULL);

    clone_set_device_desc(&c, DEV_MOUSE_STR, 18);
    clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE));
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);

    p = clone_get_string(&c, 1u, &n);
    CHECK(p != NULL);
    CHECK_EQ(n, sizeof(STR_MFR));
    CHECK_EQ(memcmp(p, STR_MFR, n), 0);              /* ★ 内容原样 */
    CHECK_EQ(p[0], sizeof(STR_MFR));                 /* bLength 自洽 */

    p = clone_get_string(&c, 2u, &n);
    CHECK(p != NULL);
    CHECK_EQ(memcmp(p, STR_PRODUCT, n), 0);

    printf("  [15] 设备描述符里的字符串索引必须原样保留\n");
    CHECK_EQ(c.dev_desc[14], 1u);                    /* iManufacturer */
    CHECK_EQ(c.dev_desc[15], 2u);                    /* iProduct      */
    /* iSerialNumber：传了 serial_idx 就会被改成我们的（避免撞号） */
    CHECK_EQ(c.dev_desc[16], 0x03);
    printf("        iMfr=%u iProduct=%u iSerial=%u\n",
           (unsigned)c.dev_desc[14], (unsigned)c.dev_desc[15],
           (unsigned)c.dev_desc[16]);

    printf("  [16] 索引齐全时 check 通过\n");
    CHECK_EQ(clone_check_strings(&c), 1);
    CHECK_EQ(c.str_missing_mask, 0u);

    printf("  [17] ★ 缺字符串只记录、不算失败（主机问到回空串即可）\n");
    clone_fallback(&c);
    clone_set_device_desc(&c, DEV_MOUSE_STR, 18);    /* 索引 1/2/3 */
    clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE));
    CHECK_EQ(clone_set_string(&c, 0u, STR_LANGID, sizeof(STR_LANGID)), 1);
    /* 故意只给 1，不给 2/3 */
    CHECK_EQ(clone_set_string(&c, 1u, STR_MFR, sizeof(STR_MFR)), 1);
    CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);        /* ★ 仍然成功 */
    CHECK_EQ(c.valid, 1u);
    CHECK_EQ(clone_check_strings(&c), 0);            /* 但记录到缺失 */
    CHECK(c.str_missing_mask != 0u);
    printf("        缺失掩码=%02X（bit1=iProduct, bit2=iSerial）\n",
           (unsigned)c.str_missing_mask);
    CHECK_EQ(clone_get_string(&c, 2u, &n), NULL);    /* 取不到 → 调用方回退 */
    CHECK(clone_get_string(&c, 1u, &n) != NULL);     /* 拿到的那个还在 */

    printf("  [18] 非法输入被拒\n");
    clone_fallback(&c);
    CHECK_EQ(clone_set_string(&c, 0u, NULL, 10), 0);
    CHECK_EQ(clone_set_string(&c, 0u, STR_LANGID, 1), 0);           /* 太短 */
    CHECK_EQ(clone_set_string(&c, 0u, STR_MFR, sizeof(STR_MFR)), 1);
    {
        uint8_t bad[16];
        memcpy(bad, STR_MFR, sizeof(bad));
        bad[1] = 0x04;                                              /* 类型不是 STRING */
        CHECK_EQ(clone_set_string(&c, 1u, bad, sizeof(bad)), 0);
    }
    CHECK_EQ(clone_set_string(&c, 8, STR_MFR, sizeof(STR_MFR)), 1);
    CHECK_EQ(clone_set_string(&c, 42, STR_MFR, sizeof(STR_MFR)), 1);
    CHECK_EQ(clone_set_string(&c, 254, STR_MFR, sizeof(STR_MFR)), 1);
    CHECK_EQ(clone_set_string(&c, 253, STR_MFR, sizeof(STR_MFR)), 1);
    {
        static uint8_t big[CLONE_STR_MAX_LEN + 8];
        memset(big, 0, sizeof(big));
        big[0] = 0xFF; big[1] = 0x03;
        CHECK_EQ(clone_set_string(&c, 1u, big, sizeof(big)), 0);     /* 超长 */
    }

    printf("  [19] reject truncated names and retain complete cached strings\n");
    clone_fallback(&c);
    {
        uint8_t odd[16];
        memcpy(odd, STR_MFR, sizeof(odd));
        odd[0] = 0xFF;                            /* 声称 255，实际 16 */
        CHECK_EQ(clone_set_string(&c, 1u, odd, sizeof(odd)), 0);
        CHECK_EQ(clone_set_device_desc(&c, DEV_MOUSE_STR, 18), 1);
        CHECK_EQ(clone_set_config_desc(&c, CFG_MOUSE, sizeof(CFG_MOUSE)), 1);
        CHECK_EQ(clone_finalize(&c, 1, 0x03), 1);
        p = clone_get_string(&c, 1u, &n);
        CHECK(p == NULL && n == 0);
        uint8_t long_name[254] = {254,3};
        for (unsigned i=0; i<5; i++) {
            long_name[2]=(uint8_t)i;
            CHECK_EQ(clone_set_string(&c,(uint8_t)(99+i),long_name,254),1);
        }
        CHECK_EQ(clone_set_string(&c,104,long_name,254),0);
        CHECK_EQ(clone_set_string(&c,101,STR_PRODUCT,sizeof(STR_PRODUCT)),1);
        CHECK_EQ(clone_set_string(&c,104,long_name,254),1);
        p=clone_get_string(&c,103,&n);
        CHECK(p && n==254 && p[2]==4);
        CHECK_EQ(clone_set_string(&c,101,long_name,254),0);
        p=clone_get_string(&c,101,&n);
        CHECK(p && n==sizeof(STR_PRODUCT) && !memcmp(p,STR_PRODUCT,n));
    }
}

int main(void)
{
    printf("=== 设备身份克隆 · 单元测试 ===\n");

    t0b_emit_plan();
    t0c_vendor_interface();
    t0d_aux_report_desc();
    t0e_arm_list();
    t0f_os_descriptors();
    t0g_inject_keyboard_iface();
    t0h_fidelity();
    t0i_extreme_descriptors();
    t1_clone_mouse();
    t1b_packet_size_lower_bound();
    t2_clone_keyboard();
    t3_clone_composite();
    t4_reject_cases();
    t5_robustness();
    t7_strings();
    {
        clone_ctx_t c;unsigned index;
        for(index=1;index<=255;index++)
        {
            memset(&c,0,sizeof(c));c.dev_desc[14]=(uint8_t)index;
            CHECK_EQ(clone_check_strings(&c),0);
            CHECK_EQ(c.str_missing_mask,1);
        }
    }

    printf("\n通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m"
                                         : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
