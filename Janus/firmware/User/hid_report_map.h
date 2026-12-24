/**
 * @file    hid_report_map.h
 * @brief   HID 报表描述符解析 —— 解决"游戏鼠标报表不标准"的问题
 *
 * ============================================================================
 * 为什么需要它
 * ============================================================================
 *
 * 透传真鼠标时，最省事的做法是"按标准 4 字节解析"：
 *     [buttons][dx][dy][wheel]
 *
 * 但现实中的鼠标经常不是这样：
 *
 *   · 带 **Report ID**（复合设备必须带）→ 报表首字节是 ID，整体偏移 1
 *   · **16 位** dx/dy（高 DPI 鼠标、部分游戏鼠标）→ 偏移和宽度都变了
 *   · 字段**顺序不同**（有的把 wheel 放最前，有的插了 AC Pan）
 *   · 按钮**不止 5 个**（侧键多、DPI 键）
 *   · 报表里有厂商自定义字段穿插在中间
 *
 * 按固定偏移解析这些设备 → **鼠标乱飘或者完全不动**。
 *
 * 正确做法：设备枚举时把它的 **HID 报表描述符**读回来，解析出
 * X / Y / Wheel / Buttons 四个字段各自的**位偏移、位宽、符号性**，
 * 之后按这份 map 去取数。
 *
 * 这就是本模块的作用。**解析一次，之后每次取数都是 O(1)。**
 *
 * ============================================================================
 * 实现范围
 * ============================================================================
 * 只解析到"够用"的程度：Input 项 + 需要的那几个全局/局部状态。
 * 不支持 Push/Pop（极少见）之外的高级特性，遇到不认识的就跳过。
 * 解析失败时**必须回退到标准 4 字节布局**（见 hid_mouse_map_t.valid）。
 */

#ifndef __HID_REPORT_MAP_H__
#define __HID_REPORT_MAP_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- HID 描述符项类型 ---- */
#define HID_ITEM_TYPE_MAIN      0u
#define HID_ITEM_TYPE_GLOBAL    1u
#define HID_ITEM_TYPE_LOCAL     2u

/* ---- 主项 tag ---- */
#define HID_TAG_INPUT           0x08u
#define HID_TAG_OUTPUT          0x09u
#define HID_TAG_FEATURE         0x0Bu
#define HID_TAG_COLLECTION      0x0Au
#define HID_TAG_END_COLLECTION  0x0Cu

/* ---- 全局项 tag ---- */
#define HID_TAG_USAGE_PAGE      0x00u
#define HID_TAG_LOGICAL_MIN     0x01u
#define HID_TAG_LOGICAL_MAX     0x02u
#define HID_TAG_REPORT_SIZE     0x07u
#define HID_TAG_REPORT_ID       0x08u
#define HID_TAG_REPORT_COUNT    0x09u

/* ---- 常用 Usage Page ---- */
#define HID_PAGE_GENERIC_DESKTOP 0x01u
#define HID_PAGE_BUTTON          0x09u

/* ---- Generic Desktop 下的 Usage ---- */
#define HID_USAGE_X             0x30u
#define HID_USAGE_Y             0x31u
#define HID_USAGE_WHEEL         0x38u

/**
 * @brief 一个报表字段在报表里的位置与解释方式
 */
typedef struct
{
    uint8_t found;
    uint8_t report_id;      /* 所属 Report ID；0xFF 表示该设备不用 Report ID */
    uint16_t bit_offset;    /* 在【去掉 Report ID 字节之后】的报表中的位偏移 */
    uint8_t  bit_size;      /* 位宽：8 / 16 / 32 … */
    int32_t  logical_min;   /* 用于判断是否带符号（<0 则有符号）*/
    int32_t  logical_max;
    uint8_t  is_relative;   /* 1 = 相对量（鼠标位移），0 = 绝对量 */
} hid_field_t;

/**
 * @brief 从一份鼠标报表描述符里解析出的字段映射
 */
typedef struct
{
    uint8_t     valid;          /* 1 = 解析成功，可信任下面的偏移 */
    uint8_t     uses_report_id; /* 1 = 报表首字节是 Report ID */
    uint8_t     mouse_report_id;/* 鼠标报表用的 ID（uses_report_id=1 时有效）*/
    uint16_t    report_bits;    /* 鼠标报表去掉 ID 后的位长 */

    hid_field_t buttons;
    hid_field_t x;
    hid_field_t y;
    hid_field_t wheel;
    uint8_t relative_count;
    struct { uint8_t report_id; uint16_t offset, bits; } relative[16];
} hid_mouse_map_t;

typedef struct {
    uint8_t valid,uses_report_id,button_count;
    hid_field_t axes[6],buttons,hat;
    uint8_t button_usage[32];
} hid_gamepad_map_t;
uint8_t hid_parse_gamepad_map(const uint8_t *desc,uint16_t length,hid_gamepad_map_t *map);
/* Updates only fields in this report ID; output uses Janus' 20-byte XInput layout. */
uint8_t hid_gamepad_decode(const hid_gamepad_map_t *map,const uint8_t *data,uint16_t length,uint8_t output[20]);
/* Clear every relative field, including fields Janus otherwise treats as opaque. */
void hid_mouse_clear_relative(const hid_mouse_map_t *map,uint8_t *data,uint16_t len);

/**
 * @brief 解析鼠标报表描述符
 * @param  desc  报表描述符原始字节
 * @param  len   描述符长度
 * @param  out   解析结果
 * @return 1 = 至少解析出 X 和 Y（可信任）；0 = 解析失败，调用方应回退到标准布局
 *
 * @note 复合描述符（键盘 + 鼠标）也能正确挑出鼠标那一部分。
 */
uint8_t hid_parse_mouse_map(const uint8_t *desc, uint16_t len, hid_mouse_map_t *out);

/**
 * @brief  按 map 从一帧报表里取字段值（带符号扩展）
 * @param  report  原始报表（若设备用 Report ID，首字节应为 ID）
 * @param  len     报表字节数
 * @return 字段值；字段不存在或越界返回 0
 */
int32_t hid_read_field(const hid_field_t *f, const uint8_t *report, uint16_t len,
                       uint8_t uses_report_id);

/**
 * @brief  把任意鼠标报表映射成统一的 (dx, dy, wheel, buttons)
 * @return 1 = 成功；0 = 报表不是鼠标报表 / 长度不足 / 无有效 map
 *
 * @note   这是 host_hid 层应该调用的唯一入口：
 *         它内部会处理 Report ID、位宽、符号性、非 5 键按钮位布局。
 */
uint8_t hid_mouse_decode(const hid_mouse_map_t *map,
                         const uint8_t *report, uint16_t len,
                         int16_t *dx, int16_t *dy, int8_t *wheel, uint8_t *buttons);

/**
 * @brief 把标准 4 字节布局塞进一个 map（解析失败时的回退方案）
 */
void hid_mouse_map_fallback(hid_mouse_map_t *out);

/* ============================================================================
 * 合成：按真设备的格式造一个报表
 * ============================================================================
 * ★ 为什么必须有这个函数
 *
 *   "设备身份克隆"只克隆描述符是不够的 —— 克隆之后被控机是按**真设备的格式**
 *   解释我们发出去的字节的。如果还用"标准 4 字节"去注入自动瞄准位移，
 *   被控机就会读错字段，轻则光标乱飘，重则完全不动。
 *
 *   所以注入路径必须反过来用同一份 map：**按字段的位偏移与位宽写进去**。
 *   于是：
 *       解析（真设备 → 我们的 dx/dy/buttons）与
 *       合成（我们的注入动作 → 真设备格式）
 *   用的是同一份 map，天然一致。
 */

/**
 * @brief 按 map 造一帧鼠标报表
 * @param out      输出缓冲
 * @param cap      缓冲容量
 * @return 写出的字节数（含 Report ID）；0 = 失败（容量不足或无有效 map）
 * @note   报表先整体清零再写字段，未使用的位（填充、厂商字段）保持 0。
 */
uint8_t hid_mouse_build(const hid_mouse_map_t *map,
                        int16_t dx, int16_t dy, int8_t wheel, uint8_t buttons,
                        uint8_t *out, uint16_t cap);

/** 一帧鼠标报表需要多少字节（含 Report ID）；0 = 无法确定（无有效 map） */
uint16_t hid_mouse_report_len(const hid_mouse_map_t *map);

/* ============================================================================
 * 键盘报表布局的极简判定（2026-10-15 审计后新增）
 * ============================================================================
 * 鼠标侧有完整解析器，键盘侧原来只有一句"Boot 报表布局是规范的，不需要解析"
 * （见 host_hid.c: on_keyboard_report）。这在下面两种真设备上会出错：
 *
 *   · **带 Report ID 的键盘**：报文首字节是 ID，r[0] 被当成修饰键位、
 *     r[2..7] 整体错位一格 → 被控机上出现"幽灵按键 / 一直按住的键"；
 *   · **NKRO 键盘**（16/32 字节报表）：按 boot 布局读会读出完全不存在的键码。
 *
 * 所以枚举时扫一眼描述符，把"要不要跳 ID 字节""是不是 boot 形状"定下来。
 * 不做完整键位映射（那需要另一套 usage→键码表），只判定这两件事。
 * ========================================================================== */

#define HID_KBD_MAX_BITMAPS      6u
#define HID_KBD_MAX_ARRAYS       2u
#define HID_KBD_MAX_REPORT_BYTES 64u

typedef struct
{
    uint8_t  parsed;            /* 1 = 描述符扫过一遍，下面的字段可信 */
    uint8_t  valid;             /* 1 = 可解码且可合成（Boot 或 NKRO/混合磁轴键盘） */
    uint8_t  uses_report_id;    /* 1 = 报文首字节是 Report ID */
    uint8_t  report_id;         /* 键盘集合选定的 Report ID */
    uint16_t bits;              /* 选定键盘报表的 Input 位总数（不含 ID 字节） */
    uint8_t  report_bytes;      /* 完整键盘报表字节数（含可能的 1 字节 Report ID，≤ 64） */
    uint8_t  boot_compatible;   /* 1 = 8 字节 boot 形状（mod + 保留 + 6 键槽） */
    uint8_t  nkro_compatible;   /* 1 = 非 boot 形状但具备可完整解码/合成的 NKRO/键槽布局 */

    uint8_t  has_mod;
    uint16_t mod_bit_offset;    /* 在去掉 ID 字节后的位偏移 */
    uint8_t  mod_bit_count;
    uint8_t  mod_usage_min;

    /* 同接口双集合兼容（如 ROG/QMK 同描述符内 RID1=Boot 6KRO + RID2=NKRO 位图） */
    uint8_t  alt_nkro_rid;
    uint8_t  alt_nkro_bytes;
    uint8_t  alt_has_mod;
    uint16_t alt_mod_bit_offset;
    uint8_t  alt_mod_bit_count;
    uint8_t  alt_mod_usage_min;

    uint8_t  bitmap_count;
    struct
    {
        uint16_t bit_offset;
        uint16_t bit_count;
        uint8_t  usage_min;
    } bitmaps[HID_KBD_MAX_BITMAPS];

    uint8_t  array_count;
    struct
    {
        uint16_t bit_offset;
        uint8_t  item_bits;
        uint8_t  item_count;
        uint8_t  usage_min;
    } arrays[HID_KBD_MAX_ARRAYS];
} hid_kbd_layout_t;

/**
 * @brief 从键盘接口的 HID 报表描述符里解析完整布局（6KRO Boot + 磁轴/机械全键无冲 NKRO）
 * @return 1 = 描述符结构合法（具体是否可收发由 out->valid / boot_compatible / nkro_compatible 指示）；0 = 描述符不可用
 */
uint8_t hid_parse_kbd_layout(const uint8_t *desc, uint16_t len, hid_kbd_layout_t *out);

/**
 * @brief 解码一帧 6KRO / NKRO / 混合键盘报表为修饰键 + 前 6 键数组 + 256 位全键无冲位图
 * @param out_rollover 可选输出：1 = 遇到 6KRO 翻转错误码(0x01..0x03)，调用方应保持上一帧已按住的键
 * @return 1 = 解码成功；0 = Report ID 不匹配 / 长度不足 / 保留字节异常 / 翻转错误
 */
uint8_t hid_kbd_decode(const hid_kbd_layout_t *kl, const uint8_t *report, uint16_t len,
                       uint8_t *out_mod, uint8_t out_keys[6], uint8_t out_bitmap[32],
                       uint8_t *out_rollover);

/**
 * @brief 按键盘布局合成一帧原生键盘报表（支持 8B/9B Boot 与 13..64B 任意分段 NKRO 报表）
 * @return 写出的总字节数（含可能的 Report ID）；0 = 布局无效或缓冲不足
 */
uint16_t hid_kbd_build(const hid_kbd_layout_t *kl, uint8_t mod,
                       const uint8_t keys[6], const uint8_t bitmap[32],
                       uint8_t *out, uint16_t cap);

#ifdef __cplusplus
}
#endif
#endif /* __HID_REPORT_MAP_H__ */
