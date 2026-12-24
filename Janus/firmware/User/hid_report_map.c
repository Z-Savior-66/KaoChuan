/**
 * @file    hid_report_map.c
 * @brief   HID 报表描述符解析实现
 *
 * HID 短项格式（HID 1.11 §6.2.2.2）：
 *
 *   bit:  7 6 5 4  3 2  1 0
 *         [ bTag  ][bType][bSize]
 *
 *   bSize: 0→0 字节, 1→1, 2→2, 3→4（注意 3 表示 4 字节，不是 3）
 *   bType: 0=Main, 1=Global, 2=Local, 3=保留
 *   数据紧随其后，**小端**
 *
 * 解析只需要三类信息：
 *   Global: UsagePage / LogicalMin / LogicalMax / ReportSize / ReportCount / ReportID
 *   Local : Usage（一个或多个）
 *   Main  : Input → 落一个字段；Collection / EndCollection → 识别是不是鼠标
 *
 * 关键处理：**Use Report ID 的语义**
 *   一旦描述符里出现 ReportID 项，之后每个"顶层集合"的位偏移都从 0 重新开始，
 *   且设备发出的报表首字节是 ID。
 */

#include "hid_report_map.h"
#include <string.h>

/* ============================ 描述符游标 ============================ */

typedef struct
{
    uint32_t usage_page;
    int32_t  logical_min;
    int32_t  logical_max;
    uint32_t report_size;
    uint32_t report_count;
    uint8_t  report_id;         /* 当前生效的 Report ID；0 = 尚未出现 */
} hid_global_t;

/** 从 1/2/4 字节小端数据取出原始值 */
static uint32_t item_data(const uint8_t *p, uint8_t size)
{
    uint32_t v = 0;
    uint8_t  i;
    for (i = 0; i < size; i++)
    {
        v |= (uint32_t)p[i] << (8u * i);
    }
    return v;
}

/** 把 N 字节数据按"有符号"解释（LogicalMin < 0 时用） */
static int32_t item_signed(const uint8_t *p, uint8_t size)
{
    uint32_t v = item_data(p, size);
    switch (size)
    {
    case 1: return (int32_t)(int8_t)v;
    case 2: return (int32_t)(int16_t)v;
    case 4: return (int32_t)v;
    default: return (int32_t)v;
    }
}

/* ============================ 主解析 ============================ */

uint8_t hid_parse_mouse_map(const uint8_t *desc, uint16_t len, hid_mouse_map_t *out)
{
    hid_global_t g;
    uint16_t     i = 0;
    uint32_t     bit_off = 0;
    uint16_t     input_bits[256];  /* Input 位偏移按 Report ID 独立累积 */
    uint8_t      any_report_id = 0;

    /* 局部项：本模块只关心 Usage（一个 Input 项最多看前 8 个 usage） */
    uint32_t     usages[8];
    uint8_t      usage_count;
    uint8_t      usage_min_set, usage_max_set;
    uint32_t     usage_min, usage_max;

    /* ★★ "鼠标报表段"的跟踪（2026-10-15 审计修复）
     *
     * 一份描述符里可能有多个 Report ID 段，例如游戏鼠标常见的
     *   Report ID 1 = 鼠标（按钮/XY/滚轮）   ← 我们要的
     *   Report ID 2 = 消费者控制（音量/播放） ← 排在后面
     * 而原来的实现取的是**整份描述符最后一段**的 report_id 与累加的 bit_off：
     *   → mouse_report_id 变成 2、report_bits 变成 16
     *   → hid_mouse_decode() 把每一帧真实鼠标报文整帧判为"不是鼠标"而丢弃，
     *     也就是**鼠标完全不动**；hid_mouse_report_len() 还会因此算小 need，
     *     让 hid_mouse_build() 越界写（ASan 实证）。
     *
     * 现在按"字段实际所在的段"记录：段内第一个鼠标字段出现时锁定该段 ID，
     * 段内位长取累加最大值；一旦遇到新的 Report ID 就冻结（离开该段）。 */
    uint8_t      mouse_seg_id     = 0xFFu;   /* 鼠标段 ID（0xFF = 无 Report ID） */
    uint8_t      have_mouse_seg   = 0u;
    uint8_t      mouse_seg_closed = 0u;
    uint16_t     mouse_seg_bits   = 0u;

    /* 当前是否处在"鼠标应用集合"内。
     * 判据：出现 Usage(Generic Desktop) + Usage(Mouse) 的 Application 集合。 */
    uint8_t      in_mouse_app = 0;
    uint8_t      collection_depth = 0;
    uint8_t      mouse_app_depth = 0;
    uint32_t     pending_usage = 0xFFFFFFFFu;   /* Application 集合的 usage */

    if (desc == NULL || out == NULL || len < 4u)
    {
        return 0u;
    }

    memset(out, 0, sizeof(*out));
    memset(&g, 0, sizeof(g));
    memset(input_bits, 0, sizeof(input_bits));
    g.report_size  = 1u;
    g.report_count = 1u;
    g.report_id    = 0u;

    /* ★ 局部项状态必须显式初始化。
     *   这几个是**局部变量**，memset(&g,...) 不会清到它们。
     *   曾经漏了这一步：usage_count 是垃圾值时
     *   `usages[usage_count++]` 会**越界写**（UB，测试恰好通过纯属栈为 0 的运气）。
     *   由 clang --analyze 抓出。 */
    usage_count   = 0u;
    usage_min     = 0u;
    usage_max     = 0u;
    usage_min_set = 0u;
    usage_max_set = 0u;

    while (i < (uint16_t)(len - 0u))
    {
        uint8_t  prefix = desc[i];
        uint8_t  bsize  = (uint8_t)(prefix & 0x03u);
        uint8_t  btype  = (uint8_t)((prefix >> 2) & 0x03u);
        uint8_t  btag   = (uint8_t)((prefix >> 4) & 0x0Fu);
        uint8_t  dlen;                       /* 数据字节数 */
        const uint8_t *dp;

        if (prefix == 0xFEu)
        {
            /* Long items have a separate length/tag header. */
            if ((uint32_t)i + 3u > len || (uint32_t)i + 3u + desc[i+1u] > len) { return 0u; }
            i = (uint16_t)(i + 3u + desc[i+1u]);
            continue;
        }

        if (bsize == 3u) { dlen = 4u; }
        else             { dlen = bsize; }

        if ((uint32_t)i + 1u + dlen > (uint32_t)len)
        {
            return 0u;
        }
        dp = &desc[i + 1u];

        /* ---------- 全局项 ---------- */
        if (btype == HID_ITEM_TYPE_GLOBAL)
        {
            switch (btag)
            {
            case HID_TAG_USAGE_PAGE:
                g.usage_page = item_data(dp, dlen);
                break;

            case HID_TAG_LOGICAL_MIN:
                g.logical_min = item_signed(dp, dlen);
                break;

            case HID_TAG_LOGICAL_MAX:
                /* 注意：Logical Max 在部分设备上按无符号写（如 0xFF 表示 255），
                 * 这里按数据宽度判断，避免把 255 读成 -1 */
                if (dlen == 1u && item_data(dp, dlen) == 0xFFu) { g.logical_max = 255; }
                else { g.logical_max = item_signed(dp, dlen); }
                break;

            case HID_TAG_REPORT_SIZE:
                g.report_size = item_data(dp, dlen);
                break;

            case HID_TAG_REPORT_COUNT:
                g.report_count = item_data(dp, dlen);
                break;

            case HID_TAG_REPORT_ID:
                if (dlen != 1u || dp[0] == 0u) { return 0u; }
                input_bits[g.report_id] = (uint16_t)bit_off;
                g.report_id = (uint8_t)item_data(dp, dlen);
                any_report_id = 1u;
                bit_off = input_bits[g.report_id];
                break;

            default:
                break;
            }
        }
        /* ---------- 局部项 ---------- */
        else if (btype == HID_ITEM_TYPE_LOCAL)
        {
            if (btag == 0x00u)               /* Usage */
            {
                /* 2 字节 Usage 是 16 位扩展 usage，本模块只关心低字节标识 */
                uint32_t u = item_data(dp, dlen);
                if (usage_count < 8u) { usages[usage_count++] = u; }
                pending_usage = u;
            }
            else if (btag == 0x01u)          /* Usage Minimum */
            {
                usage_min = item_data(dp, dlen);
                usage_min_set = 1u;
            }
            else if (btag == 0x02u)          /* Usage Maximum */
            {
                usage_max = item_data(dp, dlen);
                usage_max_set = 1u;
            }
            /* 其余（Designator / String / Delimiter）忽略 */
        }
        /* ---------- 主项 ---------- */
        else if (btype == HID_ITEM_TYPE_MAIN)
        {
            if (btag == HID_TAG_COLLECTION)
            {
                collection_depth++;
                /* Application 集合 + Usage(Mouse) → 进入鼠标上下文 */
                if (pending_usage == 0x02u && g.usage_page == HID_PAGE_GENERIC_DESKTOP)
                {
                    in_mouse_app = 1u;
                    mouse_app_depth = collection_depth;
                }
                pending_usage = 0xFFFFFFFFu;
                /* HID 规范：Collection 与 Input/Output/Feature 一样会消费掉
                 * 当前局部项状态。这里一并清掉，避免上一个集合的 usage
                 * 泄漏到下一个集合里。 */
                usage_count   = 0u;
                usage_min_set = 0u;
                usage_max_set = 0u;
            }
            else if (btag == HID_TAG_END_COLLECTION)
            {
                if (in_mouse_app && collection_depth == mouse_app_depth)
                {
                    in_mouse_app = 0u;
                }
                if (collection_depth > 0u) { collection_depth--; }
            }
            else if (btag == HID_TAG_INPUT)
            {
                uint32_t flags = item_data(dp, dlen);
                /* HID 1.11 §6.2.2.5 Input 项的 Main 数据位：
                 *   bit0  Data(0) / Constant(1)
                 *   bit1  Array(0) / Variable(1)
                 *   bit2  Absolute(0) / Relative(1)
                 * （这里曾经把 bit0 极性写反，导致按钮项被当成填充跳过 —— 由单元测试抓出） */
                uint8_t  is_const    = (uint8_t)((flags & 0x01u) ? 1u : 0u);
                uint8_t  is_variable = (uint8_t)((flags & 0x02u) ? 1u : 0u);
                uint8_t  is_relative = (uint8_t)((flags & 0x04u) ? 1u : 0u);
                uint32_t span;
                if (g.report_size > UINT16_MAX || g.report_count > UINT16_MAX) { return 0u; }
                span = g.report_size * g.report_count;
                if (span > UINT16_MAX - bit_off) { return 0u; }

                if (!is_const && in_mouse_app)
                {
                    uint8_t k;
                    for (k = 0; k < g.report_count && k < 8u; k++)
                    {
                        uint32_t u;

                        /* 取第 k 个字段的 usage：显式列表优先，否则用 Min+k */
                        if (k < usage_count)
                        {
                            u = usages[k] & 0xFFu;
                        }
                        else if (usage_min_set)
                        {
                            u = usage_min + k;
                            /* 有 Usage Max 时做上界校验：超出范围的槽位
                             * 不是我们认识的 usage，直接跳过。 */
                            if (usage_max_set && u > usage_max) { continue; }
                            u &= 0xFFu;
                        }
                        else
                        {
                            u = 0u;
                        }

                        if (g.usage_page == HID_PAGE_GENERIC_DESKTOP)
                        {
                            hid_field_t *dst = NULL;
                            if (u == HID_USAGE_X)     { dst = &out->x; }
                            else if (u == HID_USAGE_Y) { dst = &out->y; }
                            else if (u == HID_USAGE_WHEEL) { dst = &out->wheel; }

                            if (dst != NULL && !dst->found)
                            {
                                if (g.report_size == 0u || g.report_size > 32u) { return 0u; }
                                uint8_t rid = any_report_id ? g.report_id : 0xFFu;
                                if ((out->x.found && out->x.report_id != rid) ||
                                    (out->y.found && out->y.report_id != rid)) { continue; }
                                dst->found        = 1u;
                                dst->report_id    = any_report_id ? g.report_id : 0xFFu;
                                dst->bit_offset   = (uint16_t)(bit_off +
                                                    (uint32_t)k * g.report_size);
                                dst->bit_size     = (uint8_t)g.report_size;
                                dst->logical_min  = g.logical_min;
                                dst->logical_max  = g.logical_max;
                                dst->is_relative  = is_relative;
                            }
                        }
                        else if (g.usage_page == HID_PAGE_BUTTON)
                        {
                            if (!out->buttons.found)
                            {
                                if (!have_mouse_seg)
                                {
                                    have_mouse_seg = 1u;
                                    mouse_seg_id   = any_report_id ? g.report_id : 0xFFu;
                                }
                                out->buttons.found       = 1u;
                                out->buttons.report_id   = any_report_id ? g.report_id : 0xFFu;
                                out->buttons.bit_offset  = (uint16_t)bit_off;
                                out->buttons.bit_size    = (uint8_t)span;
                                out->buttons.logical_min = 0;
                                out->buttons.logical_max = (int32_t)(span - 1u);
                                out->buttons.is_relative = 0u;
                            }
                        }
                    }

                    /* Variable 项里的非 usage 字段（例如厂商填充）也占位 */
                    (void)is_variable;
                }

                if (!is_const && is_relative && span) {
                    uint8_t r=out->relative_count;
                    if (r>=16u) { return 0u; }
                    out->relative[r].report_id=any_report_id?g.report_id:0xFFu;
                    out->relative[r].offset=(uint16_t)bit_off;
                    out->relative[r].bits=(uint16_t)span;
                    out->relative_count++;
                }
                bit_off += span;

                /* 还在鼠标段里 → 记下这一段目前的最大位长 */
                if (have_mouse_seg && !mouse_seg_closed &&
                    ((any_report_id ? g.report_id : 0xFFu) == mouse_seg_id) &&
                    bit_off > mouse_seg_bits)
                {
                    mouse_seg_bits = (uint16_t)bit_off;
                }

                /* Input 项消费掉局部 usage 列表（HID 规范） */
                usage_count = 0u;
                usage_min_set = 0u;
                usage_max_set = 0u;
                pending_usage = 0xFFFFFFFFu;
            }
            /* Output / Feature 也要推进位偏移吗？
             * 不用 —— Input/Output/Feature 各自是独立的报表，
             * 偏移只在同一类报表内部累加。本模块只关心 Input。 */
        }

        i = (uint16_t)(i + 1u + dlen);
    }

    input_bits[g.report_id] = (uint16_t)bit_off;
    out->uses_report_id = any_report_id ? 1u : 0u;
    /* 描述符最后一个 ID 可能是 Consumer/Vendor，必须绑定 X/Y 所在的 ID。 */
    out->mouse_report_id = any_report_id ? out->x.report_id : 0u;
    out->report_bits = input_bits[any_report_id ? out->mouse_report_id : 0u];

    /* 至少要拿到 X 和 Y 才算解析成功 */
    if (out->x.found && out->y.found && out->x.report_id == out->y.report_id &&
        (uint32_t)out->x.bit_offset + out->x.bit_size <= out->report_bits &&
        (uint32_t)out->y.bit_offset + out->y.bit_size <= out->report_bits &&
        out->x.bit_size > 0u && out->x.bit_size <= 32u &&
        out->y.bit_size > 0u && out->y.bit_size <= 32u)
    {
        if (out->buttons.found && out->buttons.report_id != out->x.report_id) { out->buttons.found = 0u; }
        if (out->wheel.found && out->wheel.report_id != out->x.report_id) { out->wheel.found = 0u; }
        out->valid = 1u;
        return 1u;
    }
    return 0u;
}

/* ============================ 取值 ============================ */

/* 前向声明：既要给 hid_mouse_decode 用，又定义在合成那一节里 */
static uint16_t mouse_map_needed_bytes(const hid_mouse_map_t *map);
static uint16_t mouse_map_field_bytes(const hid_mouse_map_t *map);
static uint16_t mouse_map_field_bits(const hid_mouse_map_t *map);

int32_t hid_read_field(const hid_field_t *f, const uint8_t *report, uint16_t len,
                       uint8_t uses_report_id)
{
    uint16_t byte_off;
    uint8_t  skip;
    uint64_t packed = 0;
    uint32_t raw;
    uint8_t  i, bytes;
    uint8_t  shift;
    uint8_t  signed_field;

    if (f == NULL || !f->found || report == NULL ||
        f->bit_size == 0u || f->bit_size > 32u) { return 0; }

    /* 有 Report ID 时首字节是 ID，要跳过 */
    skip = uses_report_id ? 1u : 0u;
    if ((uint16_t)len <= skip) { return 0; }

    byte_off = (uint16_t)(skip + (f->bit_offset >> 3));
    shift    = (uint8_t)(f->bit_offset & 7u);
    bytes    = (uint8_t)((shift + f->bit_size + 7u) >> 3);

    if (byte_off + bytes > len) { return 0; }
    /* An unaligned 32-bit field spans five bytes. Assemble before shifting;
     * a 32-bit accumulator both loses the fifth byte and shifts by 32 (UB). */
    if(!shift){
        raw=0;
        for(i=0;i<bytes;i++)raw|=(uint32_t)report[byte_off+i]<<(8u*i);
    }else{
        for (i = 0; i < bytes; i++)packed |= (uint64_t)report[byte_off + i] << (8u * i);
        raw = (uint32_t)(packed >> shift);
    }

    if (f->bit_size < 32u)
    {
        raw &= (uint32_t)((1u << f->bit_size) - 1u);
    }

    signed_field = (uint8_t)((f->logical_min < 0) ? 1u : 0u);
    if (signed_field && f->bit_size > 0u && f->bit_size <= 32u)
    {
        /* ★ bit_size 为 32 时不能用 `1u << 32` —— 那是未定义行为
         *   （移位量必须 < 位宽）。x86 上恰好得到期望值，
         *   但编译器可以合法地把它优化成任意结果。单独处理。 */
        uint32_t signbit = (f->bit_size == 32u)
                           ? 0x80000000u
                           : ((uint32_t)1u << (f->bit_size - 1u));

        if (raw & signbit)
        {
            /* 符号扩展 */
            if (f->bit_size == 32u)
            {
                return (int32_t)raw;            /* 已是完整 32 位，无需扩展 */
            }
            raw |= ~((uint32_t)((1u << f->bit_size) - 1u));
            return (int32_t)raw;
        }
    }
    return (int32_t)raw;
}

/* ============================ 统一解码 ============================ */

uint8_t hid_mouse_decode(const hid_mouse_map_t *map,
                         const uint8_t *report, uint16_t len,
                         int16_t *dx, int16_t *dy, int8_t *wheel, uint8_t *buttons)
{
    int32_t vx, vy, vw;
    uint32_t bm = 0;

    if (map == NULL || report == NULL) { return 0u; }

    /* 有 Report ID 时校验 ID 是否匹配（否则这帧不是给鼠标的） */
    if (map->uses_report_id)
    {
        if (len < 1u) { return 0u; }
        if (report[0] != map->mouse_report_id) { return 0u; }
    }
    else if (len < 1u)
    {
        return 0u;
    }

    /* ---- 无有效 map → 回退标准 4 字节布局 ---- */
    if (!map->valid)
    {
        uint16_t base = map->uses_report_id ? 1u : 0u;
        if ((uint16_t)(base + 4u) > len) { return 0u; }
        *buttons = (uint8_t)(report[base] & 0x1Fu);
        *dx      = (int16_t)(int8_t)report[base + 1u];
        *dy      = (int16_t)(int8_t)report[base + 2u];
        *wheel   = (int8_t)report[base + 3u];
        return 1u;
    }

    /* ---- ★ 长度校验：报表必须完整 ----
     * 半解析的鼠标报表是**危险**的：例如 X 能读出、Y 越界返回 0，
     * 结果就是"位移只走一个轴"，在被控机上看是光标斜着漂。
     * 所以宁可整帧丢弃，也不做部分解码。 */
    {
        /* ★ 只要求"我们要读的字段都在"（mouse_map_field_bytes），
         *   不要求收到完整段长：合成端必须发满声明长度（hid_mouse_report_len），
         *   但**校验端宽松**才不会把合法的真实报文误丢 —— 见 field_bytes 的说明。 */
        const uint16_t need = mouse_map_field_bytes(map);
        if (need == 0u || len < (uint16_t)(need + (map->uses_report_id ? 1u : 0u)))
        {
            return 0u;
        }
    }

    /* ---- 按 map 取 ---- */
    vx = hid_read_field(&map->x, report, len, map->uses_report_id);
    vy = hid_read_field(&map->y, report, len, map->uses_report_id);
    vw = map->wheel.found
         ? hid_read_field(&map->wheel, report, len, map->uses_report_id)
         : 0;

    /* 钳到本固件的 8 位/16 位表示范围 */
    if (vx >  32767) { vx =  32767; }
    if (vx < -32767) { vx = -32767; }
    if (vy >  32767) { vy =  32767; }
    if (vy < -32767) { vy = -32767; }
    if (vw >  127)   { vw =  127; }
    if (vw < -127)   { vw = -127; }

    *dx = (int16_t)vx;
    *dy = (int16_t)vy;
    *wheel = (int8_t)vw;

    /* ---- 按钮位图 ---- */
    if (map->buttons.found)
    {
        bm = (uint32_t)hid_read_field(&map->buttons, report, len, map->uses_report_id);
    }
    /* 有效描述符没有按钮字段时即无按钮，不能把轴字节猜成按键。 */
    *buttons = (uint8_t)(bm & 0x1Fu);

    return 1u;
}

/* ============================ 合成 ============================ */

/**
 * @brief 我们**认得的字段**覆盖到多少字节（不含 Report ID）
 *
 * 用途：校验"收到的真实报文够不够读"。
 * ★ 刻意与 hid_mouse_report_len() 分开：那边是**要发出去的**长度，
 *   必须等于设备声明的整段长度；这边只关心"我们要读的字段在不在"。
 *   用声明长度去校验收到的报文是不安全的：解析稍有偏差（例如把厂商数据
 *   算进鼠标段）就会把**合法的真实报文整帧丢掉**，现象同样是"鼠标不动"。
 */
static uint16_t mouse_map_field_bytes(const hid_mouse_map_t *map);
static uint16_t mouse_map_field_bits(const hid_mouse_map_t *map);

/**
 * @brief 一份鼠标报表需要多少字节（含可能的 Report ID 字节）
 *
 * ★★ 长度以**字段自身的 bit_offset + bit_size 的上界**为准，不只看 report_bits。
 *    2026-10-15 审计：曾经只信 report_bits，而它取自"描述符最后一段"，
 *    在"鼠标段不在最后"的真设备上是错的（偏小）——
 *    偏小的 need 会让 hid_mouse_build() 通过检查后仍然越界写（ASan 实证）。
 *    字段偏移是解析时逐项记下来的，比"整段位长"更可靠。
 */
static uint16_t mouse_map_field_bytes(const hid_mouse_map_t *map)
{
    uint16_t bits = mouse_map_field_bits(map);
    if (bits == 0u) { return 0u; }
    return (uint16_t)((bits + 7u) / 8u);
}

/** 认得字段覆盖的位数（上界） */
static uint16_t mouse_map_field_bits(const hid_mouse_map_t *map)
{
    uint16_t bits = 0u;

    if (map->x.found)
    {
        uint16_t e = (uint16_t)(map->x.bit_offset + map->x.bit_size);
        if (e > bits) { bits = e; }
    }
    if (map->y.found)
    {
        uint16_t e = (uint16_t)(map->y.bit_offset + map->y.bit_size);
        if (e > bits) { bits = e; }
    }
    if (map->wheel.found)
    {
        uint16_t e = (uint16_t)(map->wheel.bit_offset + map->wheel.bit_size);
        if (e > bits) { bits = e; }
    }
    if (map->buttons.found)
    {
        uint16_t e = (uint16_t)(map->buttons.bit_offset + map->buttons.bit_size);
        if (e > bits) { bits = e; }
    }

    return bits;
}

static uint16_t mouse_map_needed_bytes(const hid_mouse_map_t *map)
{
    uint16_t bits = mouse_map_field_bits(map);
    uint16_t bytes;

    /* ★★ 还要和**整段位长**取最大值（2026-10-15 二轮审计）。
     *
     *   只按"我们认得的字段的末端"算长度是不够的：真实设备的鼠标报表里，
     *   鼠标字段之后经常还有**填充位或厂商字段**（同一个 Report ID 段内）。
     *   这时 need 会比真设备的报表短 —— 我们就会在中断端点上发一个**短报表**，
     *   而被控机的 HID 栈是按描述符里声明的整段长度来收的：
     *   长度对不上时它会把这一包**整包丢掉**（现象：鼠标完全不动，且很难查）。
     *   report_bits 是解析时按"整段每个 main item 的 span 累加"得来的，
     *   填充与厂商字段都算在内，所以取 max 才是正确的报表长度。 */
    if (map->report_bits != 0u && (uint16_t)map->report_bits > bits)
    {
        bits = map->report_bits;
    }
    if (bits == 0u) { return 0u; }

    bytes = (uint16_t)((bits + 7u) / 8u);
    if (map->uses_report_id) { bytes = (uint16_t)(bytes + 1u); }
    return bytes;
}

uint16_t hid_mouse_report_len(const hid_mouse_map_t *map)
{
    if (map == NULL) { return 0u; }

    if (!map->valid)
    {
        /* 回退布局：4 字节 + 可能的 Report ID */
        return (uint16_t)(4u + (map->uses_report_id ? 1u : 0u));
    }

    return mouse_map_needed_bytes(map);
}

/** 把一个值按 HID 的 LSB-first 位序写进报表
 *  @param cap 输出缓冲容量（字节）—— **越界就静默不写**。
 *         调用方本应先按 mouse_map_needed_bytes() 校验够不够；
 *         这里再挡一道，是因为"越界写"的代价（内存被踩、行为不可解释）
 *         远大于"少写一个字段"，历史上这里就是靠算错的 need 漏出去的。 */
static void write_bits(uint8_t *buf, uint16_t bit_off, uint8_t bit_size,
                       uint32_t value, uint16_t skip, uint16_t cap)
{
    uint16_t abs_bit = (uint16_t)(skip * 8u + bit_off);
    uint8_t  i;

    if (bit_size > 32u) { bit_size = 32u; }

    for (i = 0; i < bit_size; i++)
    {
        uint16_t b = (uint16_t)(abs_bit + i);
        uint16_t byte_idx = (uint16_t)(b >> 3);
        uint8_t  bit_idx  = (uint8_t)(b & 7u);

        if (byte_idx >= cap) { value >>= 1; continue; }   /* 越界不写 */

        if (value & (uint32_t)1u)
        {
            buf[byte_idx] |= (uint8_t)(1u << bit_idx);
        }
        else
        {
            buf[byte_idx] &= (uint8_t)~(uint8_t)(1u << bit_idx);
        }
        value >>= 1;
    }
}

uint8_t hid_mouse_build(const hid_mouse_map_t *map,
                        int16_t dx, int16_t dy, int8_t wheel, uint8_t buttons,
                        uint8_t *out, uint16_t cap)
{
    uint16_t need;
    uint16_t skip;
    uint32_t v;

    if (map == NULL || out == NULL) { return 0u; }

    need = hid_mouse_report_len(map);
    if (need == 0u || need > UINT8_MAX || cap < need) { return 0u; }
    if (map->valid)
    {
        const hid_field_t *fields[4] = {&map->x, &map->y, &map->wheel, &map->buttons};
        uint8_t index;
        for (index = 0u; index < 4u; index++)
        {
            const hid_field_t *field = fields[index];
            if (field->found && (field->bit_size == 0u || field->bit_size > 32u ||
                (uint32_t)field->bit_offset + field->bit_size > map->report_bits)) { return 0u; }
        }
    }

    memset(out, 0, need);

    skip = map->uses_report_id ? 1u : 0u;
    if (map->uses_report_id)
    {
        out[0] = map->mouse_report_id;
    }

    /* ---- 无有效 map：退回标准 4 字节布局 ---- */
    if (!map->valid)
    {
        out[skip]      = (uint8_t)(buttons & 0x1Fu);
        out[skip + 1u] = (uint8_t)dx;
        out[skip + 2u] = (uint8_t)dy;
        out[skip + 3u] = (uint8_t)wheel;
        return (uint8_t)need;
    }

    /* ---- 按字段偏移写 ----
     * 注意负数：直接转 uint32 就是补码表示，位宽以内是正确的位模式。 */
    if (map->x.found)
    {
        v = (uint32_t)(int32_t)dx;
        if (map->x.bit_size < 32u)   /* bit_size==32 时无需掩码 */
        {
            v &= (uint32_t)((1u << map->x.bit_size) - 1u);
        }
        write_bits(out, map->x.bit_offset, map->x.bit_size, v, skip, cap);
    }
    if (map->y.found)
    {
        v = (uint32_t)(int32_t)dy;
        if (map->y.bit_size < 32u)
        {
            v &= (uint32_t)((1u << map->y.bit_size) - 1u);
        }
        write_bits(out, map->y.bit_offset, map->y.bit_size, v, skip, cap);
    }
    if (map->wheel.found)
    {
        v = (uint32_t)(int32_t)wheel;
        if (map->wheel.bit_size < 32u)
        {
            v &= (uint32_t)((1u << map->wheel.bit_size) - 1u);
        }
        write_bits(out, map->wheel.bit_offset, map->wheel.bit_size, v, skip, cap);
    }
    if (map->buttons.found)
    {
        write_bits(out, map->buttons.bit_offset, map->buttons.bit_size,
                   (uint32_t)(buttons & 0x1Fu), skip, cap);
    }
    else
    {
        out[skip] |= (uint8_t)(buttons & 0x1Fu);
    }

    return (uint8_t)need;
}

/* ============================ 回退 ============================ */

void hid_mouse_map_fallback(hid_mouse_map_t *out)
{
    if (out == NULL) { return; }
    memset(out, 0, sizeof(*out));
    out->valid = 0u;                /* 明确标记"没有可信 map" */
    out->uses_report_id = 0u;
    out->mouse_report_id = 0u;
    out->report_bits = 32u;
    /* 字段留空；hid_mouse_decode 在 valid==0 时会走标准 4 字节分支 */
}

/* ============================================================================
 * 键盘报表布局的极简判定（见 hid_report_map.h 的说明）
 * ==========================================================================*/

/** Boot 键盘的 Input 位总计：mod(8) + 保留(8) + 6 个键槽(6×8) = 64 位 */
#define KBD_BOOT_BITS   64u
#define HID_PAGE_KEYBOARD 0x07u

typedef struct
{
    uint16_t usage_page;
    uint16_t report_size;
    uint16_t report_count;
    uint8_t  report_id;
} kbd_global_t;

static void kbd_add_bitmap_seg(hid_kbd_layout_t *out, uint16_t bit_off, uint16_t bit_cnt, uint8_t umin)
{
    if (bit_cnt == 0u) { return; }
    if ((uint32_t)umin + bit_cnt > 256u) { bit_cnt = (uint16_t)(256u - umin); }
    if (out->bitmap_count > 0u)
    {
        uint8_t prev = (uint8_t)(out->bitmap_count - 1u);
        if ((uint32_t)out->bitmaps[prev].bit_offset + out->bitmaps[prev].bit_count == bit_off &&
            (uint32_t)out->bitmaps[prev].usage_min + out->bitmaps[prev].bit_count == umin)
        {
            out->bitmaps[prev].bit_count = (uint16_t)(out->bitmaps[prev].bit_count + bit_cnt);
            return;
        }
    }
    if (out->bitmap_count < HID_KBD_MAX_BITMAPS)
    {
        out->bitmaps[out->bitmap_count].bit_offset = bit_off;
        out->bitmaps[out->bitmap_count].bit_count  = bit_cnt;
        out->bitmaps[out->bitmap_count].usage_min  = umin;
        out->bitmap_count++;
    }
}

uint8_t hid_parse_kbd_layout(const uint8_t *desc, uint16_t len, hid_kbd_layout_t *out)
{
    uint16_t     i = 0;
    kbd_global_t g = { 0u, 1u, 1u, 0u };
    kbd_global_t stack[4];
    uint8_t      sp = 0u;
    uint32_t     rid_bits[256];
    uint8_t      any_rid = 0u;
    uint8_t      first_rid = 0u;
    uint8_t      kbd_rid_locked = 0u;
    uint8_t      kbd_rid_has_keys = 0u;
    uint8_t      kbd_rid = 0u;
    uint8_t      alt_rid_locked = 0u;
    uint8_t      alt_rid = 0u;
    uint8_t      saw_kbd_input = 0u;
    uint8_t      depth = 0u;
    uint8_t      kbd_depth[16];
    uint16_t     usages[32];
    uint8_t      usage_count = 0u;
    uint16_t     usage_min = 0u, usage_max = 0u;
    uint8_t      has_usage_min = 0u, has_usage_max = 0u;

    if (desc == NULL || out == NULL || len < 4u) { return 0u; }

    memset(out, 0, sizeof(*out));
    memset(rid_bits, 0, sizeof(rid_bits));
    memset(kbd_depth, 0, sizeof(kbd_depth));

    while (i < len)
    {
        uint8_t prefix = desc[i];
        uint8_t bsize, btype, btag, dlen;
        const uint8_t *dp;

        if (prefix == 0xFEu)
        {
            if ((uint32_t)i + 3u > (uint32_t)len) { break; }
            dlen = desc[i + 1u];
            if ((uint32_t)i + 3u + dlen > (uint32_t)len) { break; }
            i = (uint16_t)(i + 3u + dlen);
            continue;
        }

        bsize = (uint8_t)(prefix & 0x03u);
        btype = (uint8_t)((prefix >> 2) & 0x03u);
        btag  = (uint8_t)((prefix >> 4) & 0x0Fu);
        dlen  = (bsize == 3u) ? 4u : bsize;

        if ((uint32_t)i + 1u + dlen > (uint32_t)len) { break; }
        dp = &desc[i + 1u];

        if (btype == HID_ITEM_TYPE_GLOBAL)
        {
            uint32_t val = item_data(dp, dlen);
            if (btag == HID_TAG_USAGE_PAGE)        { g.usage_page = (uint16_t)val; }
            else if (btag == HID_TAG_REPORT_SIZE)  { g.report_size = (uint16_t)(val > 0xFFFFu ? 0xFFFFu : val); }
            else if (btag == HID_TAG_REPORT_COUNT) { g.report_count = (uint16_t)(val > 0xFFFFu ? 0xFFFFu : val); }
            else if (btag == HID_TAG_REPORT_ID)
            {
                if (dlen == 0u || val == 0u || val > 254u) { return 0u; }
                any_rid = 1u;
                g.report_id = (uint8_t)val;
                if (first_rid == 0u) { first_rid = (uint8_t)val; }
            }
            else if (btag == 0x0Au) { if (sp < 4u) { stack[sp++] = g; } }
            else if (btag == 0x0Bu) { if (sp > 0u) { g = stack[--sp]; } }
        }
        else if (btype == HID_ITEM_TYPE_LOCAL)
        {
            uint32_t val = item_data(dp, dlen);
            if (dlen == 4u && (val >> 16) != 0u) { val &= 0xFFFFu; }
            if (btag == 0x00u)
            {
                if (usage_count < 32u) { usages[usage_count++] = (uint16_t)val; }
            }
            else if (btag == 0x01u) { usage_min = (uint16_t)val; has_usage_min = 1u; }
            else if (btag == 0x02u) { usage_max = (uint16_t)val; has_usage_max = 1u; }
        }
        else if (btype == HID_ITEM_TYPE_MAIN)
        {
            if (btag == HID_TAG_COLLECTION)
            {
                uint16_t col_usage = usage_count ? usages[0] : (has_usage_min ? usage_min : 0xFFFFu);
                uint8_t active = (depth > 0u && depth <= 16u) ? kbd_depth[depth - 1u] : 0u;
                if (g.usage_page == HID_PAGE_GENERIC_DESKTOP && (col_usage == 0x06u || col_usage == 0x07u))
                {
                    active = 1u;
                }
                if (depth < 16u) { kbd_depth[depth] = active; }
                depth++;
            }
            else if (btag == HID_TAG_END_COLLECTION)
            {
                if (depth > 0u) { depth--; }
            }
            else if (btag == HID_TAG_INPUT)
            {
                uint8_t  rid       = any_rid ? g.report_id : 0u;
                uint32_t item_bits = (uint32_t)g.report_size * (uint32_t)g.report_count;
                uint32_t bit_start = rid_bits[rid];
                uint8_t  flags     = (uint8_t)item_data(dp, dlen);
                uint8_t  is_const  = (uint8_t)(flags & 0x01u);
                uint8_t  is_var    = (uint8_t)((flags >> 1) & 0x01u);
                uint8_t  in_kbd    = (depth > 0u && depth <= 16u) ? kbd_depth[depth - 1u] : 0u;

                if (item_bits <= 4096u && bit_start + item_bits <= 4096u)
                {
                    if (in_kbd && item_bits > 0u)
                    {
                        if (!kbd_rid_locked)
                        {
                            kbd_rid = rid;
                            kbd_rid_locked = 1u;
                        }
                        else if (!kbd_rid_has_keys && rid != kbd_rid && !is_const && g.usage_page == HID_PAGE_KEYBOARD)
                        {
                            /* 前一个 Report ID 仅含状态/填充，切换到真正携带键盘键码的 Report ID */
                            kbd_rid = rid;
                            out->has_mod = 0u;
                            out->bitmap_count = 0u;
                            out->array_count = 0u;
                        }

                        if (rid == kbd_rid)
                        {
                            saw_kbd_input = 1u;
                            if (!is_const && g.usage_page == HID_PAGE_KEYBOARD)
                            {
                                kbd_rid_has_keys = 1u;
                                if (is_var && g.report_size == 1u)
                                {
                                    if (has_usage_min && has_usage_max && usage_max >= usage_min)
                                    {
                                        if (usage_min >= 0xE0u && usage_min <= 0xE7u && usage_max <= 0xE7u)
                                        {
                                            if (!out->has_mod)
                                            {
                                                uint16_t cnt = g.report_count;
                                                if (usage_min + cnt > 0xE8u) { cnt = (uint16_t)(0xE8u - usage_min); }
                                                out->has_mod        = 1u;
                                                out->mod_bit_offset = (uint16_t)bit_start;
                                                out->mod_usage_min  = (uint8_t)usage_min;
                                                out->mod_bit_count  = (uint8_t)cnt;
                                            }
                                        }
                                        else if (usage_min <= 0xFFu)
                                        {
                                            kbd_add_bitmap_seg(out, (uint16_t)bit_start, g.report_count, (uint8_t)usage_min);
                                        }
                                    }
                                    else if (usage_count > 0u)
                                    {
                                        uint16_t b;
                                        for (b = 0u; b < g.report_count; b++)
                                        {
                                            uint16_t u = (b < usage_count) ? usages[b] : usages[usage_count - 1u];
                                            if (u >= 0xE0u && u <= 0xE7u && !out->has_mod && b == 0u)
                                            {
                                                kbd_add_bitmap_seg(out, (uint16_t)(bit_start + b), 1u, (uint8_t)u);
                                            }
                                            else if (u <= 0xFFu)
                                            {
                                                kbd_add_bitmap_seg(out, (uint16_t)(bit_start + b), 1u, (uint8_t)u);
                                            }
                                        }
                                    }
                                }
                                else if (!is_var && g.report_size >= 4u && g.report_size <= 16u && g.report_count >= 1u)
                                {
                                    if (out->array_count < HID_KBD_MAX_ARRAYS)
                                    {
                                        uint8_t slot = out->array_count++;
                                        out->arrays[slot].bit_offset = (uint16_t)bit_start;
                                        out->arrays[slot].item_bits  = (uint8_t)g.report_size;
                                        out->arrays[slot].item_count = (uint8_t)(g.report_count > 32u ? 32u : g.report_count);
                                        out->arrays[slot].usage_min  = (has_usage_min && usage_min <= 0xFFu) ? (uint8_t)usage_min : 0u;
                                    }
                                }
                            }
                        }
                        else if (any_rid && rid != 0u && out->bitmap_count == 0u &&
                                 !is_const && g.usage_page == HID_PAGE_KEYBOARD && is_var && g.report_size == 1u)
                        {
                            /* 同接口第二键盘集合（如 RID1=6KRO + RID2=NKRO）：记录备用 NKRO Report ID 供 Host 解码 */
                            if (!alt_rid_locked) { alt_rid = rid; alt_rid_locked = 1u; }
                        }
                        if (alt_rid_locked && rid == alt_rid && !is_const &&
                            g.usage_page == HID_PAGE_KEYBOARD && is_var && g.report_size == 1u &&
                            has_usage_min && has_usage_max && usage_max >= usage_min)
                        {
                            if (usage_min >= 0xE0u && usage_min <= 0xE7u && usage_max <= 0xE7u)
                            {
                                if (!out->alt_has_mod)
                                {
                                    uint16_t cnt = g.report_count;
                                    if (usage_min + cnt > 0xE8u) { cnt = (uint16_t)(0xE8u - usage_min); }
                                    out->alt_has_mod        = 1u;
                                    out->alt_mod_bit_offset = (uint16_t)bit_start;
                                    out->alt_mod_usage_min  = (uint8_t)usage_min;
                                    out->alt_mod_bit_count  = (uint8_t)cnt;
                                }
                            }
                            else if (usage_min <= 0xFFu)
                            {
                                kbd_add_bitmap_seg(out, (uint16_t)bit_start, g.report_count, (uint8_t)usage_min);
                            }
                        }
                    }
                    rid_bits[rid] = bit_start + item_bits;
                }
            }

            usage_count = 0u;
            has_usage_min = has_usage_max = 0u;
            usage_min = usage_max = 0u;
        }

        i = (uint16_t)(i + 1u + dlen);
    }

    out->parsed         = 1u;
    out->uses_report_id = any_rid;
    out->report_id      = saw_kbd_input ? kbd_rid : first_rid;
    {
        uint32_t kbits = saw_kbd_input ? rid_bits[kbd_rid] : 0u;
        uint32_t total_bytes = ((kbits + 7u) / 8u) + (any_rid ? 1u : 0u);
        out->bits = (kbits > 0xFFFFu) ? 0xFFFFu : (uint16_t)kbits;
        out->report_bytes = (saw_kbd_input && kbits > 0u && total_bytes <= HID_KBD_MAX_REPORT_BYTES)
                          ? (uint8_t)total_bytes : 0u;
    }

    if (saw_kbd_input && out->bits == KBD_BOOT_BITS && (out->bitmap_count == 0u || alt_rid_locked) &&
        (!out->has_mod || (out->mod_bit_offset == 0u && out->mod_usage_min == 0xE0u && out->mod_bit_count == 8u)) &&
        (out->array_count == 0u || (out->array_count == 1u && out->arrays[0].bit_offset == 16u &&
                                    out->arrays[0].item_bits == 8u && out->arrays[0].item_count == 6u &&
                                    out->arrays[0].usage_min == 0u)))
    {
        out->boot_compatible = 1u;
        if (alt_rid_locked && out->bitmap_count > 0u)
        {
            uint32_t abits = rid_bits[alt_rid];
            uint32_t abytes = ((abits + 7u) / 8u) + 1u;
            if (abits > 0u && abytes <= HID_KBD_MAX_REPORT_BYTES)
            {
                out->alt_nkro_rid   = alt_rid;
                out->alt_nkro_bytes = (uint8_t)abytes;
            }
        }
    }
    else
    {
        out->boot_compatible = 0u;
    }

    out->nkro_compatible = (uint8_t)(!out->boot_compatible && out->report_bytes > 0u &&
                                     (out->bitmap_count > 0u || out->array_count > 0u));
    out->valid = (uint8_t)((out->boot_compatible || out->nkro_compatible) && out->report_bytes > 0u);
    return 1u;
}

static uint16_t read_unsigned_bits(const uint8_t *payload, uint16_t payload_bits, uint16_t bit_off, uint8_t width)
{
    uint16_t v = 0u;
    uint8_t  b;
    if (width == 0u || width > 16u || (uint32_t)bit_off + width > payload_bits) { return 0u; }
    if ((bit_off & 7u) == 0u && width == 8u) { return payload[bit_off >> 3]; }
    for (b = 0u; b < width; b++)
    {
        uint16_t p = (uint16_t)(bit_off + b);
        if (payload[p >> 3] & (1u << (p & 7u))) { v |= (uint16_t)(1u << b); }
    }
    return v;
}

static void write_unsigned_bits(uint8_t *payload, uint16_t payload_bits, uint16_t bit_off, uint8_t width, uint16_t value)
{
    uint8_t b;
    if (width == 0u || width > 16u || (uint32_t)bit_off + width > payload_bits) { return; }
    if ((bit_off & 7u) == 0u && width == 8u) { payload[bit_off >> 3] = (uint8_t)value; return; }
    for (b = 0u; b < width; b++)
    {
        uint16_t p = (uint16_t)(bit_off + b);
        uint8_t mask = (uint8_t)(1u << (p & 7u));
        if (value & (1u << b)) { payload[p >> 3] |= mask; }
        else                   { payload[p >> 3] &= (uint8_t)~mask; }
    }
}

uint8_t hid_kbd_decode(const hid_kbd_layout_t *kl, const uint8_t *report, uint16_t len,
                       uint8_t *out_mod, uint8_t out_keys[6], uint8_t out_bitmap[32],
                       uint8_t *out_rollover)
{
    uint8_t skip, i, n = 0u, mod = 0u;
    uint8_t bm[32];

    if (out_rollover) { *out_rollover = 0u; }
    if (kl == NULL || !kl->valid || report == NULL || kl->report_bytes == 0u) { return 0u; }

    skip = kl->uses_report_id ? 1u : 0u;
    if (skip && len > 0u && kl->boot_compatible && kl->alt_nkro_rid != 0u && report[0] == kl->alt_nkro_rid)
    {
        /* 同接口备用 NKRO Report ID：走下方位图解码分支 */
        if (len < kl->alt_nkro_bytes) { return 0u; }
        {
            const uint8_t *payload = report + 1u;
            const uint16_t payload_bits = (uint16_t)((len - 1u) * 8u);
            uint16_t b, code;
            uint8_t s;
            memset(bm, 0, sizeof(bm));
            if (kl->alt_has_mod)
            {
                for (b = 0u; b < kl->alt_mod_bit_count; b++)
                {
                    uint16_t pos = (uint16_t)(kl->alt_mod_bit_offset + b);
                    if (pos < payload_bits && (payload[pos >> 3] & (1u << (pos & 7u))))
                    {
                        uint16_t u = (uint16_t)(kl->alt_mod_usage_min + b);
                        if (u >= 0xE0u && u <= 0xE7u) { mod |= (uint8_t)(1u << (u - 0xE0u)); }
                    }
                }
            }
            for (s = 0u; s < kl->bitmap_count; s++)
            {
                for (b = 0u; b < kl->bitmaps[s].bit_count; b++)
                {
                    uint16_t pos = (uint16_t)(kl->bitmaps[s].bit_offset + b);
                    if (pos < payload_bits && (payload[pos >> 3] & (1u << (pos & 7u))))
                    {
                        code = (uint16_t)(kl->bitmaps[s].usage_min + b);
                        if (code >= 0xE0u && code <= 0xE7u) { mod |= (uint8_t)(1u << (code - 0xE0u)); }
                        else if (code >= 0x04u && code <= 0xFFu) { bm[code >> 3] |= (uint8_t)(1u << (code & 7u)); }
                    }
                }
            }
            bm[0xE0u >> 3] = mod;
            if (out_keys)
            {
                memset(out_keys, 0, 6u);
                for (code = 4u; code <= 255u && n < 6u; code++)
                {
                    if (code >= 0xE0u && code <= 0xE7u) { continue; }
                    if (bm[code >> 3] & (1u << (code & 7u))) { out_keys[n++] = (uint8_t)code; }
                }
            }
            if (out_mod) { *out_mod = mod; }
            if (out_bitmap) { memcpy(out_bitmap, bm, 32u); }
            return 1u;
        }
    }
    if (skip && (len == 0u || report[0] != kl->report_id)) { return 0u; }

    if (kl->boot_compatible)
    {
        if (len != (uint16_t)(8u + skip)) { return 0u; }
        if (report[skip + 1u] != 0u) { return 0u; }
        for (i = 2u; i < 8u; i++)
        {
            if (report[skip + i] >= 1u && report[skip + i] <= 3u)
            {
                if (out_rollover) { *out_rollover = 1u; }
                return 0u;
            }
        }
        memset(bm, 0, sizeof(bm));
        mod = report[skip];
        bm[0xE0u >> 3] = mod;
        if (out_keys) { memset(out_keys, 0, 6u); }
        for (i = 2u; i < 8u; i++)
        {
            uint8_t k = report[skip + i];
            if (k == 0u) { continue; }
            bm[k >> 3] |= (uint8_t)(1u << (k & 7u));
            if (out_keys && n < 6u)
            {
                uint8_t j;
                for (j = 0u; j < n && out_keys[j] != k; j++) { }
                if (j == n) { out_keys[n++] = k; }
            }
        }
        if (out_mod) { *out_mod = mod; }
        if (out_bitmap) { memcpy(out_bitmap, bm, 32u); }
        return 1u;
    }

    if (len < kl->report_bytes) { return 0u; }

    {
        const uint8_t *payload = report + skip;
        const uint16_t payload_bits = (uint16_t)((len - skip) * 8u);
        uint16_t b, code;
        uint8_t a, s;

        memset(bm, 0, sizeof(bm));

        if (kl->has_mod)
        {
            for (b = 0u; b < kl->mod_bit_count; b++)
            {
                uint16_t pos = (uint16_t)(kl->mod_bit_offset + b);
                if (pos < payload_bits && (payload[pos >> 3] & (1u << (pos & 7u))))
                {
                    uint16_t u = (uint16_t)(kl->mod_usage_min + b);
                    if (u >= 0xE0u && u <= 0xE7u) { mod |= (uint8_t)(1u << (u - 0xE0u)); }
                }
            }
        }

        for (a = 0u; a < kl->array_count; a++)
        {
            for (i = 0u; i < kl->arrays[a].item_count; i++)
            {
                uint16_t bit_off = (uint16_t)(kl->arrays[a].bit_offset + (uint16_t)i * kl->arrays[a].item_bits);
                uint16_t raw = read_unsigned_bits(payload, payload_bits, bit_off, kl->arrays[a].item_bits);
                if (raw == 0u) { continue; }
                code = (uint16_t)(kl->arrays[a].usage_min + raw);
                if (code >= 1u && code <= 3u)
                {
                    if (kl->bitmap_count == 0u)
                    {
                        if (out_rollover) { *out_rollover = 1u; }
                        return 0u;
                    }
                    continue; /* 混合 6KRO+NKRO 报表超过 6 键时，以同帧 NKRO 位图为准 */
                }
                if (code >= 0xE0u && code <= 0xE7u) { mod |= (uint8_t)(1u << (code - 0xE0u)); }
                else if (code <= 0xFFu)             { bm[code >> 3] |= (uint8_t)(1u << (code & 7u)); }
            }
        }

        for (s = 0u; s < kl->bitmap_count; s++)
        {
            for (b = 0u; b < kl->bitmaps[s].bit_count; b++)
            {
                uint16_t pos = (uint16_t)(kl->bitmaps[s].bit_offset + b);
                if (pos < payload_bits && (payload[pos >> 3] & (1u << (pos & 7u))))
                {
                    code = (uint16_t)(kl->bitmaps[s].usage_min + b);
                    if (code >= 0xE0u && code <= 0xE7u) { mod |= (uint8_t)(1u << (code - 0xE0u)); }
                    else if (code >= 0x04u && code <= 0xFFu) { bm[code >> 3] |= (uint8_t)(1u << (code & 7u)); }
                }
            }
        }

        bm[0xE0u >> 3] = mod;
        if (out_keys)
        {
            memset(out_keys, 0, 6u);
            for (code = 4u; code <= 255u && n < 6u; code++)
            {
                if (code >= 0xE0u && code <= 0xE7u) { continue; }
                if (bm[code >> 3] & (1u << (code & 7u))) { out_keys[n++] = (uint8_t)code; }
            }
        }
        if (out_mod) { *out_mod = mod; }
        if (out_bitmap) { memcpy(out_bitmap, bm, 32u); }
        return 1u;
    }
}

uint16_t hid_kbd_build(const hid_kbd_layout_t *kl, uint8_t mod,
                       const uint8_t keys[6], const uint8_t bitmap[32],
                       uint8_t *out, uint16_t cap)
{
    uint8_t skip, i, n = 0u;
    uint8_t bm[32];

    if (kl == NULL || !kl->valid || out == NULL || kl->report_bytes == 0u || cap < kl->report_bytes)
    {
        return 0u;
    }

    memset(out, 0, kl->report_bytes);
    skip = kl->uses_report_id ? 1u : 0u;
    if (skip) { out[0] = kl->report_id; }

    if (bitmap != NULL) { memcpy(bm, bitmap, 32u); }
    else                { memset(bm, 0, sizeof(bm)); }

    if (keys != NULL)
    {
        for (i = 0u; i < 6u; i++)
        {
            uint8_t k = keys[i];
            if (k != 0u) { bm[k >> 3] |= (uint8_t)(1u << (k & 7u)); }
        }
    }
    bm[0xE0u >> 3] = mod;

    if (kl->boot_compatible)
    {
        uint16_t code;
        out[skip] = mod;
        if (keys != NULL)
        {
            for (i = 0u; i < 6u; i++)
            {
                uint8_t k = keys[i];
                if (k != 0u && !(k >= 0xE0u && k <= 0xE7u))
                {
                    uint8_t j;
                    for (j = 0u; j < n && out[skip + 2u + j] != k; j++) { }
                    if (j == n && n < 6u) { out[skip + 2u + n++] = k; }
                }
            }
        }
        for (code = 4u; code <= 255u && n < 6u; code++)
        {
            uint8_t j;
            if (code >= 0xE0u && code <= 0xE7u) { continue; }
            if (!(bm[code >> 3] & (1u << (code & 7u)))) { continue; }
            for (j = 0u; j < n && out[skip + 2u + j] != (uint8_t)code; j++) { }
            if (j == n) { out[skip + 2u + n++] = (uint8_t)code; }
        }
        return kl->report_bytes;
    }

    {
        uint8_t *payload = out + skip;
        const uint16_t payload_bits = (uint16_t)((kl->report_bytes - skip) * 8u);
        uint16_t b, code;
        uint8_t a, s;

        if (kl->has_mod)
        {
            for (b = 0u; b < kl->mod_bit_count; b++)
            {
                uint16_t u = (uint16_t)(kl->mod_usage_min + b);
                if (u >= 0xE0u && u <= 0xE7u && (mod & (1u << (u - 0xE0u))))
                {
                    uint16_t pos = (uint16_t)(kl->mod_bit_offset + b);
                    if (pos < payload_bits) { payload[pos >> 3] |= (uint8_t)(1u << (pos & 7u)); }
                }
            }
        }

        for (a = 0u; a < kl->array_count; a++)
        {
            uint8_t slot = 0u;
            uint16_t max_val = (kl->arrays[a].item_bits >= 16u) ? 0xFFFFu : (uint16_t)((1u << kl->arrays[a].item_bits) - 1u);
            for (code = 4u; code <= 255u && slot < kl->arrays[a].item_count; code++)
            {
                if (code >= 0xE0u && code <= 0xE7u) { continue; }
                if (!(bm[code >> 3] & (1u << (code & 7u)))) { continue; }
                if (code >= kl->arrays[a].usage_min && (uint16_t)(code - kl->arrays[a].usage_min) <= max_val)
                {
                    uint16_t bit_off = (uint16_t)(kl->arrays[a].bit_offset + (uint16_t)slot * kl->arrays[a].item_bits);
                    write_unsigned_bits(payload, payload_bits, bit_off, kl->arrays[a].item_bits,
                                        (uint16_t)(code - kl->arrays[a].usage_min));
                    slot++;
                }
            }
        }

        for (s = 0u; s < kl->bitmap_count; s++)
        {
            for (b = 0u; b < kl->bitmaps[s].bit_count; b++)
            {
                code = (uint16_t)(kl->bitmaps[s].usage_min + b);
                if (code <= 0xFFu && (bm[code >> 3] & (1u << (code & 7u))))
                {
                    uint16_t pos = (uint16_t)(kl->bitmaps[s].bit_offset + b);
                    if (pos < payload_bits) { payload[pos >> 3] |= (uint8_t)(1u << (pos & 7u)); }
                }
            }
        }
    }

    return kl->report_bytes;
}

void hid_mouse_clear_relative(const hid_mouse_map_t *map,uint8_t *data,uint16_t len)
{
    uint8_t i;
    if(!map || !data || !map->valid)return;
    for(i=0;i<map->relative_count;i++) {
        uint32_t first,last,bit;
        uint8_t id=map->uses_report_id?map->mouse_report_id:0xFFu;
        if(map->relative[i].report_id!=id)continue;
        first=map->relative[i].offset+(map->uses_report_id?8u:0u);
        last=first+map->relative[i].bits;if(last>(uint32_t)len*8u)last=(uint32_t)len*8u;
        for(bit=first;bit<last;bit++)data[bit>>3]&=(uint8_t)~(1u<<(bit&7u));
    }
}

/* Generic USB HID joystick/gamepad inputs. Vendor protocols are not guessed. */
typedef struct {uint32_t page,size,count;int32_t min,max;uint8_t id;} gp_hid_global_t;
uint8_t hid_parse_gamepad_map(const uint8_t *data,uint16_t length,hid_gamepad_map_t *map)
{
    gp_hid_global_t g={0},stack[4];uint8_t sp=0,depth=0,gamepad[16]={0};
    uint16_t offsets[256]={0},usages[32]={0},usage_min=0,usage_max=0;unsigned used=0,at=0;
    if(!map)return 0;memset(map,0,sizeof(*map));g.id=255;
    if(!data)return 0;
    while(at<length){
        uint8_t prefix=data[at++],n=(uint8_t)(prefix&3u),type=(prefix>>2)&3u,tag=prefix>>4;uint32_t value=0;int32_t signed_value;unsigned j;
        if(prefix==0xFEu){if(at+2u>length)return 0;n=data[at];at+=2;if(at+n>length)return 0;at+=n;continue;}
        if(n==3)n=4;if(at+n>length)return 0;
        for(j=0;j<n;j++)value|=(uint32_t)data[at+j]<<(8*j);at+=n;
        signed_value=n==1?(int8_t)value:n==2?(int16_t)value:(int32_t)value;
        if(type==1){
            if(tag==0)g.page=value;else if(tag==1)g.min=signed_value;else if(tag==2)g.max=g.min<0?signed_value:(int32_t)value;
            else if(tag==7)g.size=value;else if(tag==8){if(!value||value>=255)return 0;g.id=(uint8_t)value;map->uses_report_id=1;}
            else if(tag==9)g.count=value;
            else if(tag==10){if(sp>=4)return 0;stack[sp++]=g;}
            else if(tag==11){if(!sp)return 0;g=stack[--sp];}
        }else if(type==2){
            if(tag==0 && used<32)usages[used++]=(uint16_t)value;
            else if(tag==1)usage_min=(uint16_t)value;else if(tag==2)usage_max=(uint16_t)value;
        }else if(type==0){
            if(tag==10){
                uint16_t u=used?usages[0]:usage_min;uint8_t active=depth?gamepad[depth-1]:0;
                if(depth>=16)return 0;if(value==1 && g.page==1 && (u==4 || u==5 || u==8))active=1;gamepad[depth++]=active;
            }else if(tag==12){if(!depth)return 0;--depth;}
            else if(tag==8){
                uint32_t bits=g.size*g.count,start=offsets[g.id];
                if(!g.size || g.size>32 || g.count>64 || bits>4096 || start+bits>4096)return 0;
                if(depth && gamepad[depth-1] && !(value&1u) && (value&2u) && !(value&4u)){
                    for(j=0;j<g.count;j++){
                        uint16_t u=j<used?usages[j]:(usage_max>=usage_min && usage_min+j<=usage_max?(uint16_t)(usage_min+j):0);
                        hid_field_t *field=0;
                        if(g.page==1 && u>=0x30 && u<=0x35)field=&map->axes[u-0x30];
                        if(g.page==1 && u==0x39)field=&map->hat;
                        if(g.page==9 && g.size==1 && map->button_count<32){
                            if(!map->button_count){field=&map->buttons;map->button_usage[0]=(uint8_t)u;map->button_count=1;}
                            else if(map->buttons.report_id==g.id && start+j==map->buttons.bit_offset+map->button_count){map->button_usage[map->button_count++]=(uint8_t)u;map->buttons.bit_size=map->button_count;}
                        }
                        if(field && !field->found){field->found=1;field->report_id=g.id;field->bit_offset=(uint16_t)(start+j*g.size);field->bit_size=(uint8_t)g.size;field->logical_min=g.min;field->logical_max=g.max;}
                    }
                }
                offsets[g.id]=(uint16_t)(start+bits);
            }
            used=0;usage_min=usage_max=0;
        }
    }
    if(depth || sp)return 0;
    map->valid=(uint8_t)(map->axes[0].found && map->axes[1].found && map->axes[0].logical_max>map->axes[0].logical_min && map->axes[1].logical_max>map->axes[1].logical_min);
    return map->valid;
}
static uint8_t gp_field_active(const hid_field_t *field,const hid_gamepad_map_t *map,const uint8_t *data,uint16_t length)
{return field->found && (!map->uses_report_id || (length && data[0]==field->report_id));}
static int32_t gp_axis_value(const hid_field_t *field,const hid_gamepad_map_t *map,const uint8_t *data,uint16_t length,uint8_t trigger)
{
    int64_t lo=field->logical_min,hi=field->logical_max,v=hid_read_field(field,data,length,map->uses_report_id);
    if(hi<=lo)return 0;if(v<lo)v=lo;if(v>hi)v=hi;
    return (int32_t)(trigger?(v-lo)*255/(hi-lo):(v-lo)*65534/(hi-lo)-32767);
}
uint8_t hid_gamepad_decode(const hid_gamepad_map_t *map,const uint8_t *data,uint16_t length,uint8_t output[20])
{
    uint8_t result[20],any=0;unsigned i;const hid_field_t *field;
    static const uint8_t action[16]={12,13,14,15,8,9,5,4,6,7,10,0,1,2,3,255};
    if(!map||!map->valid||!data||!output)return 0;
    for(i=0;i<8;i++){
        field=i<6?&map->axes[i]:i==6?&map->buttons:&map->hat;
        if(gp_field_active(field,map,data,length)){
            if((uint32_t)field->bit_offset+field->bit_size>(uint32_t)(length-(map->uses_report_id?1u:0u))*8u)return 0;any=1;
        }
    }
    if(!any)return 0;memcpy(result,output,20);result[0]=0;result[1]=20;
    for(i=0;i<6;i++)if(gp_field_active(&map->axes[i],map,data,length)){
        uint8_t trigger=(uint8_t)((i==2||i==5) && map->axes[3].found && map->axes[4].found);
        int32_t value=gp_axis_value(&map->axes[i],map,data,length,trigger);unsigned offset=i==0?6:i==1?8:i==2?(trigger?4:10):i==3?10:i==4?12:trigger?5:12;
        if(trigger)result[offset]=(uint8_t)value;else {if(i==1 || i==4 || (i==5 && !trigger))value=-value;result[offset]=(uint8_t)value;result[offset+1]=(uint8_t)((uint32_t)value>>8);}
    }
    if(gp_field_active(&map->buttons,map,data,length)){
        uint32_t raw=(uint32_t)hid_read_field(&map->buttons,data,length,map->uses_report_id);uint16_t buttons=(uint16_t)(result[2]|((uint16_t)result[3]<<8));
        buttons&=15u;
        for(i=0;i<map->button_count;i++){unsigned u=map->button_usage[i];if((raw&(1u<<i)) && u && u<=16 && action[u-1]<16)buttons|=(uint16_t)(1u<<action[u-1]);}
        result[2]=(uint8_t)buttons;result[3]=(uint8_t)(buttons>>8);
    }
    if(gp_field_active(&map->hat,map,data,length)){
        static const uint8_t hats[8]={1,9,8,10,2,6,4,5};int32_t h=hid_read_field(&map->hat,data,length,map->uses_report_id)-map->hat.logical_min;
        result[2]=(uint8_t)((result[2]&0xF0u)|(h>=0 && h<8?hats[h]:0));
    }
    memcpy(output,result,20);return 1;
}
