/**
 * @file    test_hid_map.c
 * @brief   HID 报表描述符解析器的单元测试
 *
 * 用六份**贴近真实设备**的描述符验证：
 *   1. 标准 4 字节鼠标（无 Report ID）
 *   2. 带 Report ID 的鼠标
 *   3. 16 位位移的游戏鼠标（带符号）
 *   4. 复合设备（键盘 + 鼠标，各有 Report ID）—— 必须挑出鼠标
 *   5. 字段顺序非标准（wheel 在 X/Y 之前）
 *   6. 垃圾描述符 → 必须回退到标准布局且不崩
 *
 * 编译：cc -std=c11 -Wall -Wextra -IUser -Itests/stubs \
 *          tests/test_hid_map.c User/hid_report_map.c -o /tmp/t2 && /tmp/t2
 */

#include <stdio.h>
#include <string.h>

#include "hid_report_map.h"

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

/* ============================ 1. 标准 4 字节鼠标（无 RID） ============================ */

static const uint8_t DESC_STD[] = {
    0x05, 0x01,             /* Usage Page (Generic Desktop) */
    0x09, 0x02,             /* Usage (Mouse) */
    0xA1, 0x01,             /* Collection (Application) */
    0x09, 0x01,             /*   Usage (Pointer) */
    0xA1, 0x00,             /*   Collection (Physical) */
    0x05, 0x09,             /*     Usage Page (Button) */
    0x19, 0x01,             /*     Usage Min (1) */
    0x29, 0x05,             /*     Usage Max (5) */
    0x15, 0x00,             /*     Logical Min (0) */
    0x25, 0x01,             /*     Logical Max (1) */
    0x95, 0x05,             /*     Report Count (5) */
    0x75, 0x01,             /*     Report Size (1) */
    0x81, 0x02,             /*     Input (Data,Var,Abs)  → 5 位按钮 */
    0x95, 0x01,             /*     Report Count (1) */
    0x75, 0x03,             /*     Report Size (3) */
    0x81, 0x01,             /*     Input (Const)         → 3 位填充 */
    0x05, 0x01,             /*     Usage Page (Generic Desktop) */
    0x09, 0x30,             /*     Usage (X) */
    0x09, 0x31,             /*     Usage (Y) */
    0x09, 0x38,             /*     Usage (Wheel) */
    0x15, 0x81,             /*     Logical Min (-127) */
    0x25, 0x7F,             /*     Logical Max (127) */
    0x75, 0x08,             /*     Report Size (8) */
    0x95, 0x03,             /*     Report Count (3) */
    0x81, 0x06,             /*     Input (Data,Var,Rel)  → X,Y,Wheel 各 8 位 */
    0xC0,
    0xC0,
};

/* ============================ 2. 带 Report ID 的鼠标 ============================ */

static const uint8_t DESC_RID[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x85, 0x01,             /*   Report ID (1) */
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09,             /*     Button page */
    0x19, 0x01, 0x29, 0x03, /*     3 个按钮 */
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x03, 0x75, 0x01,
    0x81, 0x02,             /*     3 位按钮 */
    0x95, 0x01, 0x75, 0x05,
    0x81, 0x01,             /*     5 位填充 → 合计 1 字节 */
    0x05, 0x01,
    0x09, 0x30, 0x09, 0x31, /*     X, Y */
    0x15, 0x81, 0x25, 0x7F,
    0x75, 0x08, 0x95, 0x02,
    0x81, 0x06,             /*     X,Y 各 8 位 */
    0xC0, 0xC0,
};

/* ============================ 3. 16 位位移的游戏鼠标 ============================ */

static const uint8_t DESC_16BIT[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09,
    0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x05, 0x75, 0x01,
    0x81, 0x02,             /*     5 位按钮 */
    0x95, 0x03, 0x75, 0x01,
    0x81, 0x01,             /*     3 位填充 → 1 字节 */
    0x05, 0x01,
    0x09, 0x30, 0x09, 0x31,
    0x16, 0x01, 0x80,       /*     Logical Min = 0x8001 = -32767（2 字节） */
    0x26, 0xFF, 0x7F,       /*     Logical Max = 0x7FFF = 32767 */
    0x75, 0x10,             /*     Report Size (16) */
    0x95, 0x02,             /*     Report Count (2) */
    0x81, 0x06,             /*     X,Y 各 16 位 */
    0x09, 0x38,             /*     Wheel */
    0x15, 0x81, 0x25, 0x7F,
    0x75, 0x08, 0x95, 0x01,
    0x81, 0x06,             /*     Wheel 8 位 */
    0xC0, 0xC0,
};

/* ============================ 4. 复合：键盘(RID1) + 鼠标(RID2) ============================ */

static const uint8_t DESC_COMPOSITE[] = {
    /* ---- 键盘接口，RID = 1 ---- */
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x85, 0x01,             /*     Report ID (1) */
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,   /* 8 位修饰键 */
    0x95, 0x06, 0x75, 0x08, 0x81, 0x00,   /* 6 个键槽（Array） */
    0xC0,
    /* ---- 鼠标接口，RID = 2 ---- */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x85, 0x02,             /*     Report ID (2) */
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x81, 0x02,   /* 5 位按钮 */
    0x95, 0x03, 0x75, 0x01, 0x81, 0x01,   /* 3 位填充 */
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7F,
    0x75, 0x08, 0x95, 0x03, 0x81, 0x06,   /* X,Y,Wheel */
    0xC0, 0xC0,
};

/* ============================================================================
 * 4b. ★★ 反向顺序：鼠标段在前、别的 Report ID 段在后
 *
 * 为什么必须专门测这一种：原来的解析取的是"整份描述符**最后一段**"的
 * report_id 与累加的 bit_off，于是这个形状会得到
 *     mouse_report_id = 2（错）、report_bits = 16（错）
 * → hid_mouse_decode() 把每一帧真实鼠标报文都判成"不是鼠标"整帧丢弃
 *   （现象：鼠标完全不动），hid_mouse_report_len() 还会算小 need，
 *   让 hid_mouse_build() 越界写（ASan 实证）。
 *
 * 而原来的复合用例恰好是"键盘 RID1 在前、鼠标 RID2 在最后"，
 * 两个错误互相抵消 —— 所以全绿。这个用例就是补上那个盲区。
 * 形状取自 Logitech Unifying / M185 一类：RID1=鼠标，RID2=消费者控制。
 * ========================================================================== */
static const uint8_t DESC_MOUSE_FIRST[] = {
    /* ---- RID 1：鼠标（5 按钮 + X/Y/滚轮 各 8 位 = 32 bit） ---- */
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x85, 0x01,             /*     Report ID (1) */
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x05, 0x75, 0x01, 0x81, 0x02,   /* 5 位按钮 */
    0x95, 0x03, 0x75, 0x01, 0x81, 0x01,   /* 3 位填充 */
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
    0x15, 0x81, 0x25, 0x7F,
    0x75, 0x08, 0x95, 0x03, 0x81, 0x06,   /* X,Y,Wheel 各 8 位 */
    0xC0, 0xC0,
    /* ---- RID 2：消费者控制（16 bit，排在鼠标之后） ---- */
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01,
    0x85, 0x02,             /*     Report ID (2) */
    0x15, 0x00, 0x26, 0xFF, 0x03,
    0x19, 0x00, 0x2A, 0xFF, 0x03,
    0x75, 0x10, 0x95, 0x01, 0x81, 0x00,   /* 16 位 Array */
    0xC0,
};

/* ============================ 5. 顺序非标准：Wheel 在 X/Y 之前 ============================ */

static const uint8_t DESC_ODDORDER[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,
    0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x01,
    0x15, 0x00, 0x25, 0x01,
    0x95, 0x01, 0x75, 0x01, 0x81, 0x02,   /* 1 位按钮 */
    0x95, 0x01, 0x75, 0x07, 0x81, 0x01,   /* 7 位填充 → 1 字节 */
    0x05, 0x01, 0x09, 0x38,               /* Wheel 先来 */
    0x15, 0x81, 0x25, 0x7F,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x06,   /* 8 位 */
    0x09, 0x30, 0x09, 0x31,               /* 然后 X, Y */
    0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
    0xC0, 0xC0,
};

/* ============================ 测试 ============================ */

static void t1_standard(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [1] 标准 4 字节鼠标（无 Report ID）\n");
    CHECK_EQ(hid_parse_mouse_map(DESC_STD, sizeof(DESC_STD), &m), 1);
    CHECK_EQ(m.valid, 1);
    CHECK_EQ(m.uses_report_id, 0);
    CHECK_EQ(m.buttons.found, 1);
    CHECK_EQ(m.buttons.bit_offset, 0);
    CHECK_EQ(m.x.bit_offset, 8);
    CHECK_EQ(m.x.bit_size, 8);
    CHECK_EQ(m.y.bit_offset, 16);
    CHECK_EQ(m.wheel.bit_offset, 24);
    CHECK_EQ(m.report_bits, 32);

    {
        const uint8_t rep[4] = { 0x01, 0x0A, 0xF6, 0x02 };   /* L 键, +10, -10, +2 */
        CHECK_EQ(hid_mouse_decode(&m, rep, 4, &dx, &dy, &w, &b), 1);
        CHECK_EQ(b, 1);
        CHECK_EQ(dx, 10);
        CHECK_EQ(dy, -10);
        CHECK_EQ(w, 2);
    }
}

static void t2_report_id(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [2] 带 Report ID 的鼠标\n");
    CHECK_EQ(hid_parse_mouse_map(DESC_RID, sizeof(DESC_RID), &m), 1);
    CHECK_EQ(m.uses_report_id, 1);
    CHECK_EQ(m.mouse_report_id, 1);
    CHECK_EQ(m.buttons.found, 1);
    CHECK_EQ(m.buttons.bit_offset, 0);
    CHECK_EQ(m.buttons.bit_size, 3);
    CHECK_EQ(m.x.bit_offset, 8);
    CHECK_EQ(m.y.bit_offset, 16);
    CHECK_EQ(m.wheel.found, 0);                        /* 这个描述符没有 wheel */

    {
        const uint8_t rep[4] = { 0x01, 0x02, 0x05, 0xFB };  /* RID=1, 右键, +5, -5 */
        CHECK_EQ(hid_mouse_decode(&m, rep, 4, &dx, &dy, &w, &b), 1);
        CHECK_EQ(b, 2);
        CHECK_EQ(dx, 5);
        CHECK_EQ(dy, -5);
        CHECK_EQ(w, 0);
    }
    /* ★ Report ID 不匹配 → 必须拒绝，不能当成鼠标数据用 */
    {
        const uint8_t rep[4] = { 0x02, 0x02, 0x05, 0xFB };
        CHECK_EQ(hid_mouse_decode(&m, rep, 4, &dx, &dy, &w, &b), 0);
    }
}

static void t3_16bit(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [3] 16 位位移的游戏鼠标\n");
    CHECK_EQ(hid_parse_mouse_map(DESC_16BIT, sizeof(DESC_16BIT), &m), 1);
    CHECK_EQ(m.x.bit_offset, 8);
    CHECK_EQ(m.x.bit_size, 16);
    CHECK_EQ(m.y.bit_offset, 24);
    CHECK_EQ(m.y.bit_size, 16);
    CHECK_EQ(m.wheel.bit_offset, 40);
    CHECK_EQ(m.wheel.bit_size, 8);
    CHECK_EQ(m.report_bits, 48);
    CHECK(m.x.logical_min < 0);                        /* 有符号 → 会做符号扩展 */

    {
        /* btn=0x03, x=+256(0x0100), y=-256(0xFF00), wheel=+3 */
        const uint8_t rep[6] = { 0x03, 0x00, 0x01, 0x00, 0xFF, 0x03 };
        CHECK_EQ(hid_mouse_decode(&m, rep, 6, &dx, &dy, &w, &b), 1);
        CHECK_EQ(b, 3);
        CHECK_EQ(dx, 256);
        CHECK_EQ(dy, -256);                            /* ★ 符号扩展正确 */
        CHECK_EQ(w, 3);
    }
}

static void t4b_mouse_segment_not_last(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [4b] ★ 鼠标段在前、别的 Report ID 段在后（真鼠标常见形状）\n");
    CHECK_EQ(hid_parse_mouse_map(DESC_MOUSE_FIRST, sizeof(DESC_MOUSE_FIRST), &m), 1);
    CHECK_EQ(m.valid, 1);
    CHECK_EQ(m.uses_report_id, 1);
    CHECK_EQ(m.mouse_report_id, 1);          /* ★ 必须是鼠标那一段的 ID，不是最后一段 */
    CHECK_EQ(m.report_bits, 32);             /* ★ 鼠标段 4 字节字段，不是后面那段的 16 */
    CHECK_EQ(hid_mouse_report_len(&m), 5);   /* 4 字节 + 1 字节 Report ID */

    /* 真实鼠标报文必须能解出来（修复前这里是 0 = 整帧丢弃 → 鼠标不动） */
    {
        const uint8_t ms[5] = { 0x01, 0x01, 0x0A, 0xF6, 0x00 };
        CHECK_EQ(hid_mouse_decode(&m, ms, 5, &dx, &dy, &w, &b), 1);
        CHECK_EQ(dx, 10);
        CHECK_EQ(dy, -10);
        CHECK_EQ(b, 1);
    }

    /* 合成的报表：长度必须与解析出来的口径一致，且首字节是鼠标 RID */
    {
        uint8_t buf[16];
        CHECK_EQ(hid_mouse_build(&m, 10, -10, 0, 1, buf, sizeof(buf)), 5);
        CHECK_EQ(buf[0], 1);
        CHECK_EQ(hid_mouse_build(&m, 10, -10, 0, 1, buf, 4), 0);  /* 不够就必须拒绝 */
    }

    /* 消费者控制那段（RID=2）不能被当鼠标 */
    {
        const uint8_t cons[3] = { 0x02, 0x00, 0x00 };
        CHECK_EQ(hid_mouse_decode(&m, cons, 3, &dx, &dy, &w, &b), 0);
    }
}

/* ---- 键盘报表描述符：标准 boot 形状 / 带 Report ID / NKRO ---- */
static const uint8_t KBD_BOOT_DESC[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,   /* 修饰键 8 位 */
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,   /* 保留 8 位 */
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
    0x81, 0x00,                            /* 6 个键槽 */
    0xC0,
};
static const uint8_t KBD_RID_DESC[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x85, 0x02,                            /* ★ Report ID = 2 */
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x81, 0x00,
    0xC0,
};
static const uint8_t KBD_NKRO_DESC[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01,
    0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x65, 0x81, 0x02,   /* 101 位按键位图 = NKRO */
    0xC0,
};

static void t4c_keyboard_layout(void)
{
    hid_kbd_layout_t k;

    printf("  [4c] ★ 键盘布局判定：要不要跳 Report ID、是不是 boot 形状\n");

    CHECK_EQ(hid_parse_kbd_layout(KBD_BOOT_DESC, sizeof(KBD_BOOT_DESC), &k), 1);
    CHECK_EQ(k.parsed, 1);
    CHECK_EQ(k.uses_report_id, 0);
    CHECK_EQ(k.bits, 64);
    CHECK_EQ(k.boot_compatible, 1);

    CHECK_EQ(hid_parse_kbd_layout(KBD_RID_DESC, sizeof(KBD_RID_DESC), &k), 1);
    CHECK_EQ(k.uses_report_id, 1);      /* ★ 必须知道要跳过首字节 */
    CHECK_EQ(k.report_id, 2);
    CHECK_EQ(k.bits, 64);
    CHECK_EQ(k.boot_compatible, 1);     /* 8 字节 + ID，仍按 boot 解释 */

    CHECK_EQ(hid_parse_kbd_layout(KBD_NKRO_DESC, sizeof(KBD_NKRO_DESC), &k), 1);
    CHECK_EQ(k.bits, 101);              /* ★ NKRO：不是 boot 形状 */
    CHECK_EQ(k.boot_compatible, 0);

    CHECK_EQ(hid_parse_kbd_layout(NULL, 0, &k), 0);
}

static void t4_composite(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [4] 复合设备（键盘 RID1 + 鼠标 RID2）\n");
    CHECK_EQ(hid_parse_mouse_map(DESC_COMPOSITE, sizeof(DESC_COMPOSITE), &m), 1);
    CHECK_EQ(m.valid, 1);
    CHECK_EQ(m.mouse_report_id, 2);                    /* ★ 必须挑出鼠标那份 */
    CHECK_EQ(m.buttons.found, 1);

    /* 键盘报表（RID=1，8 字节）喂进来 → 必须拒绝，不能当鼠标 */
    {
        const uint8_t kbd[8] = { 0x01, 0x00, 0x00, 0x04, 0, 0, 0, 0 };
        CHECK_EQ(hid_mouse_decode(&m, kbd, 8, &dx, &dy, &w, &b), 0);
    }
    /* 鼠标报表（RID=2）→ 正常解码 */
    {
        /* 鼠标报表 = 5 字节：RID + buttons + dx + dy + wheel */
        const uint8_t rep[5] = { 0x02, 0x04, 0x14, 0xEC, 0x00 };
        CHECK_EQ(hid_mouse_decode(&m, rep, 5, &dx, &dy, &w, &b), 1);
        CHECK_EQ(b, 4);
        CHECK_EQ(dx, 20);
        CHECK_EQ(dy, -20);
    }
}

static void t5_odd_order(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [5] 字段顺序非标准（Wheel 在 X/Y 之前）\n");
    CHECK_EQ(hid_parse_mouse_map(DESC_ODDORDER, sizeof(DESC_ODDORDER), &m), 1);
    CHECK_EQ(m.buttons.bit_offset, 0);
    CHECK_EQ(m.wheel.bit_offset, 8);                   /* ★ 跟着描述符走 */
    CHECK_EQ(m.x.bit_offset, 16);
    CHECK_EQ(m.y.bit_offset, 24);
    CHECK_EQ(m.report_bits, 32);

    {
        const uint8_t rep[4] = { 0x01, 0xFE, 0x64, 0x9C };  /* L, wheel=-2, x=100, y=-100 */
        CHECK_EQ(hid_mouse_decode(&m, rep, 4, &dx, &dy, &w, &b), 1);
        CHECK_EQ(b, 1);
        CHECK_EQ(w, -2);
        CHECK_EQ(dx, 100);
        CHECK_EQ(dy, -100);
    }
}

static void t6_fallback(void)
{
    hid_mouse_map_t m;
    int16_t dx; int16_t dy; int8_t w; uint8_t b;

    printf("  [6] 垃圾/空描述符 → 回退标准布局\n");
    {
        const uint8_t junk[8] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0xFF, 0x12, 0x34 };
        CHECK_EQ(hid_parse_mouse_map(junk, sizeof(junk), &m), 0);
        hid_mouse_map_fallback(&m);
        CHECK_EQ(m.valid, 0);

        {
            const uint8_t rep[4] = { 0x02, 0x07, 0xF9, 0x01 };
            CHECK_EQ(hid_mouse_decode(&m, rep, 4, &dx, &dy, &w, &b), 1);
            CHECK_EQ(b, 2);
            CHECK_EQ(dx, 7);
            CHECK_EQ(dy, -7);
            CHECK_EQ(w, 1);
        }
    }
    /* 空描述符不能崩 */
    CHECK_EQ(hid_parse_mouse_map(NULL, 0, &m), 0);
    CHECK_EQ(hid_parse_mouse_map(DESC_STD, 3, &m), 0);     /* 截断 */
    /* 截断的描述符不能读越界、不能崩 */
    CHECK_EQ(hid_parse_mouse_map(DESC_STD, 20, &m), 0);

    printf("  [7] 报表过短 → 拒绝而不是越界读\n");
    {
        CHECK_EQ(hid_parse_mouse_map(DESC_STD, sizeof(DESC_STD), &m), 1);
        {
            const uint8_t rep[2] = { 0x01, 0x02 };
            CHECK_EQ(hid_mouse_decode(&m, rep, 2, &dx, &dy, &w, &b), 0);
        }
        {
            const uint8_t rep[4] = { 0x01, 0x02, 0x03, 0x04 };
            CHECK_EQ(hid_mouse_decode(&m, rep, 0, &dx, &dy, &w, &b), 0);
        }
    }
}

/* ============================ 合成与往返 ============================ */

/**
 * 往返测试：解析描述符 → 按 map 合成报表 → 再解析回来 → 值必须一致。
 *
 * 这是对"解析"与"合成"这一对的**最强验证**：
 * 两者只要有一个的位序/偏移/符号扩展写错，往返就对不上。
 * 对克隆场景尤其重要 —— 克隆了真设备的格式之后，
 * 注入必须用同一份 map 造报表，否则被控机会读错字段。
 */
static void roundtrip(const char *name, const uint8_t *desc, uint16_t dlen,
                      int16_t dx, int16_t dy, int8_t wheel, uint8_t btn)
{
    hid_mouse_map_t m;
    uint8_t  buf[32];
    uint8_t  n;
    int16_t  ox, oy;
    int8_t   ow;
    uint8_t  ob;

    printf("  [R] %s\n", name);

    CHECK_EQ(hid_parse_mouse_map(desc, dlen, &m), 1);
    /* ★★ 报表长度必须覆盖"整段"：鼠标字段之后带填充/厂商字段时，
     *    只按认得字段的末端算会发出**短报表**，被控机会整包丢掉（鼠标不动）。
     *    构造：按键 5bit + 3bit 填充 + X8 + Y8 + 滚轮8 + 厂商填充 8bit（同一 Report ID 段）。 */
    {
        static const uint8_t D_PAD[] = {
            0x05, 0x01,        /* Usage Page (Generic Desktop) */
            0x09, 0x02,        /* Usage (Mouse) */
            0xA1, 0x01,        /* Collection (Application) */
            0x85, 0x02,        /*   Report ID (2) */
            0x09, 0x01,        /*   Usage (Pointer) */
            0xA1, 0x00,        /*   Collection (Physical) */
            0x05, 0x09,        /*     Usage Page (Button) */
            0x19, 0x01, 0x29, 0x05,
            0x15, 0x00, 0x25, 0x05,
            0x95, 0x05, 0x75, 0x01,
            0x81, 0x02,        /*     Input (Data,Var,Abs)  ← 5 bit */
            0x95, 0x01, 0x75, 0x03,
            0x81, 0x03,        /*     Input (Const)        ← 3 bit 填充 */
            0x05, 0x01,        /*     Usage Page (Generic Desktop) */
            0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
            0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
                               /*     X / Y / Wheel       ← 24 bit */
            0x06, 0x00, 0xFF,  /*     Usage Page (Vendor) */
            0x09, 0x01, 0x95, 0x01, 0x75, 0x08, 0x81, 0x02,
                               /*     Vendor 填充           ← 8 bit（我们的字段之外） */
            0xC0, 0xC0
        };
        hid_mouse_map_t mp;
        uint8_t buf[16];
        CHECK_EQ(hid_parse_mouse_map(D_PAD, sizeof(D_PAD), &mp), 1);
        CHECK_EQ(mp.valid, 1u);
        /* 1(ID) + 5 = 6 字节：**必须**是 6，只按字段末端算会得 5（短一字节） */
        CHECK_EQ(hid_mouse_report_len(&mp), 6);
        {
            const uint8_t n = hid_mouse_build(&mp, 7, -3, 1, 0x03u, buf, sizeof(buf));
            CHECK_EQ(n, 6);
            CHECK_EQ(buf[0], 2u);            /* Report ID */
            CHECK_EQ(buf[1], 0x03u);         /* 按键 */
            CHECK_EQ(buf[2], 7u);            /* X */
            CHECK_EQ(buf[3], (uint8_t)(int8_t)-3);   /* Y */
            CHECK_EQ(buf[4], 1u);            /* 滚轮 */
            CHECK_EQ(buf[5], 0u);            /* ★ 厂商填充位保持 0（但必须发出去） */
        }
    }

    /* ★★ 超长鼠标段（>255 位）：位长不许饱和，否则发出的报表比设备声明的短
     *    （被控机整包丢弃 → 鼠标不动）；而**校验收到的报文**只要求字段够读。 */
    {
        /* 鼠标字段 4 字节 + 厂商数据 30 字节 = 34 字节 = 272 位（>255） */
        static uint8_t D_BIG[64];
        {
            static const uint8_t HEAD[] = {
                0x05, 0x01, 0x09, 0x02, 0xA1, 0x01,        /* Mouse application */
                0x05, 0x09, 0x19, 0x01, 0x29, 0x05,
                0x15, 0x00, 0x25, 0x05, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02,
                0x95, 0x01, 0x75, 0x03, 0x81, 0x03,        /* 5 键 + 3 填充 */
                0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38,
                0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x03, 0x81, 0x06,
                                                          /* X/Y/滚轮 = 24 位 */
                0x06, 0x00, 0xFF,                          /* Vendor page */
                0x09, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00,
                0x95, 0x1E, 0x75, 0x08, 0x81, 0x02,        /* 厂商 30 字节 */
                0xC0
            };
            memcpy(D_BIG, HEAD, sizeof(HEAD));
        }
        {
            hid_mouse_map_t mb;
            uint8_t buf[64];
            uint8_t real[40];
            int16_t dx = 0, dy = 0; int8_t wh = 0; uint8_t bt = 0;

            CHECK_EQ(hid_parse_mouse_map(D_BIG, sizeof(D_BIG), &mb), 1);
            CHECK_EQ(mb.valid, 1u);
            CHECK_EQ(mb.report_bits, 272);           /* ★ 不饱和（原来会截成 255） */
            CHECK_EQ(hid_mouse_report_len(&mb), 34u);/* ★ 4 + 30 字节 */
            {
                const uint8_t n = hid_mouse_build(&mb, 5, 6, 0, 0x01u, buf, sizeof(buf));
                CHECK_EQ(n, 34u);
                CHECK_EQ(buf[0], 0x01u);             /* 按键 */
                CHECK_EQ(buf[1], 5u);                /* X */
                CHECK_EQ(buf[2], 6u);                /* Y */
            }

            /* 真设备发的是**完整段长**（34 字节）→ 必须解得出来 */
            memset(real, 0, sizeof(real));
            real[1] = 9;    /* X */
            real[2] = (uint8_t)(int8_t)-4;
            CHECK_EQ(hid_mouse_decode(&mb, real, 34u, &dx, &dy, &wh, &bt), 1);
            CHECK_EQ(dx, 9);
            CHECK_EQ(dy, -4);

            /* ★ 校验端是**宽松**的：只发 4 字节（字段够读）也应当能解 ——
             *   用"整段长度"去校验会把某些设备的合法报文整帧丢掉。 */
            CHECK_EQ(hid_mouse_decode(&mb, real, 4u, &dx, &dy, &wh, &bt), 1);
            CHECK_EQ(dx, 9);

            /* 字段都读不全（3 字节）→ 必须丢弃 */
            CHECK_EQ(hid_mouse_decode(&mb, real, 3u, &dx, &dy, &wh, &bt), 0);
        }
    }

    CHECK_EQ(hid_mouse_report_len(&m) > 0, 1);
    CHECK(hid_mouse_report_len(&m) <= sizeof(buf));

    n = hid_mouse_build(&m, dx, dy, wheel, btn, buf, sizeof(buf));
    CHECK_EQ(n, hid_mouse_report_len(&m));

    CHECK_EQ(hid_mouse_decode(&m, buf, n, &ox, &oy, &ow, &ob), 1);
    CHECK_EQ(ox, dx);
    CHECK_EQ(oy, dy);
    CHECK_EQ(ow, wheel);
    CHECK_EQ(ob, (uint8_t)(btn & 0x1Fu));
}

static void t8_build_roundtrip(void)
{
    printf("  [8] ★ 合成 + 往返一致性\n");

    roundtrip("标准 4 字节鼠标", DESC_STD, sizeof(DESC_STD), 37, -42, 3, 0x01);
    roundtrip("负值边界 (-127/127)", DESC_STD, sizeof(DESC_STD), -127, 127, -128 + 1, 0x1F);
    roundtrip("零值", DESC_STD, sizeof(DESC_STD), 0, 0, 0, 0);
    roundtrip("带 Report ID", DESC_RID, sizeof(DESC_RID), 11, -11, 0, 0x02);
    roundtrip("16 位位移", DESC_16BIT, sizeof(DESC_16BIT), 3000, -3000, 5, 0x1F);
    roundtrip("16 位位移极值", DESC_16BIT, sizeof(DESC_16BIT), 32767, -32767, 127, 0x1F);
    roundtrip("复合设备（RID2 鼠标）", DESC_COMPOSITE, sizeof(DESC_COMPOSITE), 20, -20, 7, 0x04);
    roundtrip("字段乱序", DESC_ODDORDER, sizeof(DESC_ODDORDER), 100, -100, -2, 0x01);

    printf("  [9] 合成的报表首字节是 Report ID（复合设备时必须对）\n");
    {
        hid_mouse_map_t m;
        uint8_t buf[32];
        CHECK_EQ(hid_parse_mouse_map(DESC_COMPOSITE, sizeof(DESC_COMPOSITE), &m), 1);
        CHECK(hid_mouse_build(&m, 1, 2, 3, 4, buf, sizeof(buf)) > 0);
        CHECK_EQ(buf[0], 2);                 /* ★ 必须是鼠标的 RID */
    }

    printf("  [10] 容量不足时拒绝而不是越界\n");
    {
        hid_mouse_map_t m;
        uint8_t buf[32];
        CHECK_EQ(hid_parse_mouse_map(DESC_16BIT, sizeof(DESC_16BIT), &m), 1);
        CHECK_EQ(hid_mouse_build(&m, 1, 1, 0, 0, buf, 2), 0);   /* 需要 6 字节 */
        CHECK_EQ(hid_mouse_build(&m, 1, 1, 0, 0, buf, 6), 6);
    }

    printf("  [11] 填充位在合成后保持为 0\n");
    {
        hid_mouse_map_t m;
        uint8_t buf[32];
        uint8_t n;
        CHECK_EQ(hid_parse_mouse_map(DESC_STD, sizeof(DESC_STD), &m), 1);
        memset(buf, 0xEE, sizeof(buf));                 /* 故意填脏 */
        n = hid_mouse_build(&m, 0, 0, 0, 0x03, buf, sizeof(buf));
        CHECK_EQ(n, 4);
        CHECK_EQ(buf[0], 0x03);                         /* 低 5 位是按钮 */
        CHECK_EQ(buf[0] & 0xE0, 0x00);                  /* ★ 高 3 位填充必须是 0 */
    }
}

static void t9_mouse_report_id_is_not_last_id(void)
{
    static const uint8_t consumer[] = {
        0x05,0x0C,0x09,0x01,0xA1,0x01,0x85,0x02,
        0x75,0x10,0x95,0x01,0x81,0x00,0xC0
    };
    static const uint8_t resume_mouse_id[] = {
        0x06,0x00,0xFF,0x09,0x01,0xA1,0x01,0x85,0x01,
        0x75,0x08,0x95,0x01,0x81,0x01,0xC0
    };
    uint8_t descriptor[sizeof(DESC_RID) + sizeof(consumer) + sizeof(resume_mouse_id)];
    uint8_t report[5] = {1,1,7,(uint8_t)-3,0};
    hid_mouse_map_t map;
    int16_t dx,dy; int8_t wheel; uint8_t buttons;
    printf("  [12] 鼠标后有其它 Report ID，及再次切回同一 ID 的位偏移\n");
    memcpy(descriptor,DESC_RID,sizeof(DESC_RID));
    memcpy(descriptor+sizeof(DESC_RID),consumer,sizeof(consumer));
    CHECK(hid_parse_mouse_map(descriptor,sizeof(DESC_RID)+sizeof(consumer),&map));
    CHECK_EQ(map.mouse_report_id,1); CHECK_EQ(map.report_bits,24);
    CHECK(hid_mouse_decode(&map,report,4,&dx,&dy,&wheel,&buttons));
    CHECK_EQ(dx,7); CHECK_EQ(dy,-3);
    memcpy(descriptor+sizeof(DESC_RID)+sizeof(consumer),resume_mouse_id,sizeof(resume_mouse_id));
    CHECK(hid_parse_mouse_map(descriptor,sizeof(descriptor),&map));
    CHECK_EQ(map.mouse_report_id,1); CHECK_EQ(map.report_bits,32);
    CHECK(!hid_mouse_decode(&map,report,2,&dx,&dy,&wheel,&buttons));
}

int main(void)
{
    printf("=== HID 报表描述符解析器 · 单元测试 ===\n");

    t1_standard();
    t2_report_id();
    t3_16bit();
    t4_composite();
    t4b_mouse_segment_not_last();
    t4c_keyboard_layout();
    t5_odd_order();
    t6_fallback();
    t8_build_roundtrip();
    t9_mouse_report_id_is_not_last_id();

    printf("\n通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m"
                                         : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
