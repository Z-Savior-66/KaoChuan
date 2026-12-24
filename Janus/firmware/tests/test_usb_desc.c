/**
 * @file    test_usb_desc.c
 * @brief   设备描述符层的单元测试 —— 被控机看到的那份"自我介绍"
 *
 * 为什么值得测（2026-10-15 二轮审计）：
 *   这个文件**不碰任何寄存器**（只操作数组），却没被任何主机测试覆盖过 ——
 *   于是"每次开机往全局数组后面越界写 24 字节"这种问题活到了第二轮：
 *   `usb_desc_build_serial()` 按 24 个字符（50 字节）写，而数组按
 *   `DESC_STRING_SERIAL_LEN = 26` 申请，bLength 也声明 26。
 *   现在这条路径有测试了，而且长度**由常量推导**，不可能再对不上。
 *
 * 覆盖：
 *   · 序列号字符串描述符：长度自洽 / 内容正确 / 无越界（配 ASan 跑）
 *   · 两个 wDescriptorLength 回填是否真的等于报表描述符长度
 *   · bInterval 是否真的写进了两个端点描述符
 *   · VID/PID 写入位置
 *   · 字符串索引查表（0..3 与越界）
 *
 * 编译：见 tests/run.sh 第 2b 步（连 ASan 一起跑）
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "usb_desc.h"
#include "hid_report_map.h"

/* ============================ 测试框架 ============================ */

static int g_pass, g_fail;

#define CASE(name) do { printf("  [%s]\n", (name)); } while (0)

#define CHECK(cond) do {                                                    \
        if (cond) { g_pass++; }                                             \
        else {                                                              \
            g_fail++;                                                       \
            printf("    \033[31mFAIL\033[0m %s:%d  %s\n",                   \
                   __FILE__, __LINE__, #cond);                              \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b) do {                                                 \
        long _a = (long)(a), _b = (long)(b);                                \
        if (_a == _b) { g_pass++; }                                         \
        else {                                                              \
            g_fail++;                                                       \
            printf("    \033[31mFAIL\033[0m %s:%d  %s == %s  (%ld != %ld)\n", \
                   __FILE__, __LINE__, #a, #b, _a, _b);                     \
        }                                                                   \
    } while (0)

/* ---- bsp_uid() 的桩：真机读 0x1FFFF7E8 那三个字，主机上换成固定值 ---- */
static uint32_t s_test_uid[3] = { 0x11223344u, 0x55AA66BBu, 0xDEADBEEFu };

void bsp_uid(uint32_t uid[3])
{
    uid[0] = s_test_uid[0];
    uid[1] = s_test_uid[1];
    uid[2] = s_test_uid[2];
}

/* ============================ 用例 ============================ */

static void t1_serial_descriptor(void)
{
    CASE("序列号字符串描述符：长度自洽、内容正确、不越界");

    memset(Desc_String_Serial, 0xEE, DESC_STRING_SERIAL_LEN);
    usb_desc_build_serial();

    /* ① bLength 必须等于数组长度（原来声明 26、实际写 50） */
    CHECK_EQ(Desc_String_Serial[0], DESC_STRING_SERIAL_LEN);
    CHECK_EQ(Desc_String_Serial[1], 0x03u);            /* STRING */
    /* 数组是按 DESC_STRING_SERIAL_LEN 申请的（见 usb_desc.c 的定义） */

    /* ② 内容：与 UID 的十六进制一致（大端 nibble 顺序、UTF-16 低字节在前） */
    {
        char want[64];
        snprintf(want, sizeof(want), "%08X%08X%08X",
                 (unsigned)s_test_uid[0], (unsigned)s_test_uid[1], (unsigned)s_test_uid[2]);
        CHECK_EQ(strlen(want), SERIAL_HEX_CHARS);
        {
            size_t k;
            for (k = 0; k < strlen(want); k++)
            {
                CHECK_EQ(Desc_String_Serial[2 + k * 2], (uint8_t)want[k]);
                CHECK_EQ(Desc_String_Serial[3 + k * 2], 0x00u);   /* UTF-16 高字节 = 0 */
            }
        }
    }

    /* ③ 不能有"没写到"的残留（说明长度算大了） */
    {
        uint16_t k;
        for (k = 0; k < DESC_STRING_SERIAL_LEN; k++)
        {
            CHECK(Desc_String_Serial[k] != 0xEEu);
        }
    }

    /* ④ 确定性 + 换一个 UID 结果必须不同（两块板子不能撞序列号） */
    {
        uint8_t first[DESC_STRING_SERIAL_LEN];
        memcpy(first, Desc_String_Serial, DESC_STRING_SERIAL_LEN);
        usb_desc_build_serial();
        CHECK(memcmp(first, Desc_String_Serial, DESC_STRING_SERIAL_LEN) == 0);

        s_test_uid[0] ^= 0x1u;
        usb_desc_build_serial();
        CHECK(memcmp(first, Desc_String_Serial, DESC_STRING_SERIAL_LEN) != 0);
        s_test_uid[0] ^= 0x1u;
    }
}

static void t2_report_lengths(void)
{
    CASE("HID 的 wDescriptorLength 必须等于实际转发的报表描述符长度");

    usb_desc_sync_report_lengths();

    /* 偏移见 usb_desc.c 的 DESC_CFG_*_REPORT_LEN_OFF。
     * _Len 这两个常量本身就是 sizeof(数组)（在 usb_desc.c 里定义），
     * 所以这条断言等价于"声明的长度 == 实际转发的字节数"。 */
    CHECK_EQ((int)Desc_Config[25], (int)(Desc_Report_Keyboard_Len & 0xFFu));
    CHECK_EQ((int)Desc_Config[26], (int)(Desc_Report_Keyboard_Len >> 8));
    CHECK_EQ((int)Desc_Config[50], (int)(Desc_Report_Mouse_Len & 0xFFu));
    CHECK_EQ((int)Desc_Config[51], (int)(Desc_Report_Mouse_Len >> 8));

    /* 长度常量与真实长度必须一致（手写常量漂了就会截断/多读） */
    CHECK_EQ(Desc_Report_Keyboard_Len, 63u);
    CHECK_EQ(Desc_Report_Mouse_Len, 64u);
    CHECK_EQ(DESC_REPORT_KB_LEN, Desc_Report_Keyboard_Len);
    CHECK_EQ(DESC_REPORT_MS_LEN, Desc_Report_Mouse_Len);
    hid_mouse_map_t mouse;
    CHECK(hid_parse_mouse_map(Desc_Report_Mouse,Desc_Report_Mouse_Len,&mouse));
    CHECK_EQ(mouse.x.bit_size,16u);CHECK_EQ(mouse.y.bit_size,16u);CHECK_EQ(mouse.wheel.bit_size,8u);
    CHECK_EQ(mouse.x.logical_min,-32767);CHECK_EQ(hid_mouse_report_len(&mouse),6u);
}

static void t3_interval(void)
{
    CASE("bInterval 必须写进两个端点描述符（偏移 33 / 58）");

    usb_desc_set_interval(1u);          /* 8K */
    CHECK_EQ(Desc_Config[33], 1u);
    CHECK_EQ(Desc_Config[58], 1u);

    usb_desc_set_interval(4u);          /* 1K（HS: 2^3 × 125us = 1ms） */
    CHECK_EQ(Desc_Config[33], 4u);
    CHECK_EQ(Desc_Config[58], 4u);

    usb_desc_set_interval(0u);          /* 0 非法 → 夹到 1 */
    CHECK_EQ(Desc_Config[33], 1u);

    usb_desc_set_interval(1u);
}

static void t4_vidpid_and_strings(void)
{
    const uint8_t *p;
    uint16_t       n = 0u;
    uint16_t       vid = 0u, pid = 0u;

    CASE("VID/PID 写入位置 + 字符串索引查表");

    usb_desc_set_vidpid(0x1234u, 0xABCDu);
    usb_desc_get_vidpid(&vid, &pid);
    CHECK_EQ(vid, 0x1234u);
    CHECK_EQ(pid, 0xABCDu);
    /* 小端、且在设备描述符里的偏移与 usb_desc.h 一致 */
    CHECK_EQ(Desc_Device[8], 0x34u);
    CHECK_EQ(Desc_Device[9], 0x12u);
    CHECK_EQ(Desc_Device[10], 0xCDu);
    CHECK_EQ(Desc_Device[11], 0xABu);

    /* 索引 0..3 都要能取到；越界必须返回 NULL，而不是野指针 */
    p = usb_desc_get_string(0u, &n); CHECK(p != NULL); CHECK(n >= 4u);
    p = usb_desc_get_string(1u, &n); CHECK(p != NULL); CHECK(n >= 4u);
    p = usb_desc_get_string(2u, &n); CHECK(p != NULL); CHECK(n >= 4u);
    CHECK_EQ(n,18u);if(p)CHECK_EQ(p[0],n);
    p = usb_desc_get_string(3u, &n); CHECK(p != NULL);
    CHECK_EQ(n, DESC_STRING_SERIAL_LEN);
    CHECK(usb_desc_get_string(4u, &n) == NULL);
    CHECK(usb_desc_get_string(255u, &n) == NULL);

    usb_desc_set_vidpid(DEF_USB_VID, DEF_USB_PID);
}

static void t5_config_self_consistency(void)
{
    CASE("配置描述符自洽：wTotalLength / bNumInterfaces / 各 bLength 串起来正好走完");

    const uint16_t total = (uint16_t)(Desc_Config[2] | ((uint16_t)Desc_Config[3] << 8));
    CHECK_EQ(total, Desc_Config_Len);              /* 声明的长度就是真实长度 */
    CHECK_EQ(Desc_Config[4], 2u);                  /* 两个接口（键盘 + 鼠标） */

    {
        uint16_t off = 0u;
        uint8_t  n_if = 0u, n_ep = 0u, n_hid = 0u;
        while (off + 2u <= Desc_Config_Len)
        {
            const uint8_t blen  = Desc_Config[off];
            const uint8_t btype = Desc_Config[off + 1u];
            CHECK(blen >= 2u);
            CHECK((uint16_t)(off + blen) <= Desc_Config_Len);  /* 不许越界 */
            if (btype == 0x04u) { n_if++; }
            if (btype == 0x05u) { n_ep++; }
            if (btype == 0x21u) { n_hid++; }
            off = (uint16_t)(off + blen);
        }
        CHECK_EQ(off, Desc_Config_Len);   /* 正好走完，没有多余/缺失字节 */
        CHECK_EQ(n_if, 2u);
        CHECK_EQ(n_ep, 2u);
        CHECK_EQ(n_hid, 2u);
    }
}

/**
 * 带厂商接口的配置描述符（模拟游戏鼠标）：接口0 鼠标 / 接口1 HID协议0 / 接口2 键盘
 * 用来验证"按接口号查"这件事：官方设备栈只给接口号，不能按"0=键盘 1=鼠标"猜。
 */
static const uint8_t CFG_3IF[] = {
    0x09, 0x02, 0x54, 0x00, 0x03, 0x01, 0x00, 0xA0, 0x32,
    0x09, 0x04, 0x00, 0x00, 0x01, 0x03, 0x01, 0x02, 0x00,   /* 接口0 = 鼠标 */
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x34, 0x00,
    0x07, 0x05, 0x81, 0x03, 0x08, 0x00, 0x01,
    0x09, 0x04, 0x01, 0x00, 0x01, 0x03, 0x00, 0x00, 0x00,   /* 接口1 = HID 协议0 */
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x40, 0x00,
    0x07, 0x05, 0x83, 0x03, 0x40, 0x00, 0x01,
    0x09, 0x04, 0x02, 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,   /* 接口2 = 键盘 */
    0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 0x3E, 0x00,
    0x07, 0x05, 0x82, 0x03, 0x08, 0x00, 0x01
};

static void t6_iface_lookup(void)
{
    const uint8_t *hid;
    uint16_t       hlen = 0u;

    CASE("按接口号查协议与 HID 描述符（设备栈只给接口号，不能按协议猜）");

    /* 自带布局：接口 0 = 键盘(协议1)、接口 1 = 鼠标(协议2) */
    CHECK_EQ(usb_desc_iface_protocol(Desc_Config, Desc_Config_Len, 0u), 0x01u);
    CHECK_EQ(usb_desc_iface_protocol(Desc_Config, Desc_Config_Len, 1u), 0x02u);
    CHECK_EQ(usb_desc_iface_protocol(Desc_Config, Desc_Config_Len, 2u), 0xFFu);  /* 没有 */

    hid = usb_desc_hid_desc_for_iface(Desc_Config, Desc_Config_Len, 0u, &hlen);
    CHECK(hid != NULL);
    CHECK_EQ(hlen, 9u);
    CHECK_EQ((int)hid[1], 0x21);                       /* HID 描述符 */
    CHECK_EQ((int)(hid - Desc_Config), 18);            /* 自带布局：键盘 HID 在偏移 18 */

    hid = usb_desc_hid_desc_for_iface(Desc_Config, Desc_Config_Len, 1u, &hlen);
    CHECK(hid != NULL);
    CHECK_EQ((int)(hid - Desc_Config), 43);            /* 鼠标 HID 在偏移 43 */

    /* 克隆场景：接口顺序完全不同（0 = 鼠标、1 = 厂商、2 = 键盘） */
    CHECK_EQ(usb_desc_iface_protocol(CFG_3IF, sizeof(CFG_3IF), 0u), 0x02u);
    CHECK_EQ(usb_desc_iface_protocol(CFG_3IF, sizeof(CFG_3IF), 1u), 0x00u);
    CHECK_EQ(usb_desc_iface_protocol(CFG_3IF, sizeof(CFG_3IF), 2u), 0x01u);
    CHECK_EQ(usb_desc_iface_protocol(CFG_3IF, sizeof(CFG_3IF), 3u), 0xFFu);

    hid = usb_desc_hid_desc_for_iface(CFG_3IF, sizeof(CFG_3IF), 2u, &hlen);
    CHECK(hid != NULL);
    CHECK_EQ((int)(hid - CFG_3IF), 68);                /* 键盘那一个（接口2），不是第一个 */

    hid = usb_desc_hid_desc_for_iface(CFG_3IF, sizeof(CFG_3IF), 1u, &hlen);
    CHECK(hid != NULL);
    CHECK_EQ((int)(hid - CFG_3IF), 43);                /* 厂商接口（接口1）自己的 HID 描述符 */
    CHECK_EQ((int)hid[7], 0x40);                       /* 长度字段没被我们改过（0x40） */

    /* 不存在的接口 / 空指针必须安全 */
    hid = usb_desc_hid_desc_for_iface(CFG_3IF, sizeof(CFG_3IF), 7u, &hlen);
    CHECK(hid == NULL);
    CHECK_EQ(hlen, 0u);
    hid = usb_desc_hid_desc_for_iface(NULL, 0u, 0u, &hlen);
    CHECK(hid == NULL);
    CHECK_EQ(usb_desc_iface_protocol(NULL, 0u, 0u), 0xFFu);
}

int main(void)
{
    printf("=== KM002 固件 · 设备描述符层单元测试 ===\n");

    usb_desc_sync_report_lengths();
    usb_desc_build_serial();

    t1_serial_descriptor();
    t2_report_lengths();
    t3_interval();
    t4_vidpid_and_strings();
    t5_config_self_consistency();
    t6_iface_lookup();

    printf("\n----------------------------------------\n");
    printf("通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
