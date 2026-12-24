/**
 * @file    hid_clone.h
 * @brief   设备身份克隆 —— 让被控机看到的键鼠与真设备一致
 *
 * ============================================================================
 * 为什么需要
 * ============================================================================
 * 直接用自己的描述符（"KM002 5 键 8 位鼠标"）会有三个问题：
 *
 *   1. 游戏按 VID/PID 认设备。不认识的设备可能落到默认灵敏度/DPI 曲线，
 *      或有设备白名单的逻辑（某些反作弊会比对已知设备）
 *   2. **报表格式不同** → 游戏对同样的 dx/dy 解释不同，瞄准手感直接变了
 *   3. 游戏鼠标的侧键、宏键、DPI 切换接口，用自己的 5 键描述符全部丢失
 *
 * 所以要把真设备的描述符**克隆**过来。
 *
 * ============================================================================
 * 克隆的三层
 * ============================================================================
 * | 层 | 内容 | 本模块 |
 * |---|---|---|
 * | L1 | VID / PID | ✅ |
 * | L2 | 设备描述符全字段 + 字符串描述符 | ✅ |
 * | L3 | **配置描述符全结构 + HID 报表描述符** | ✅ |
 *
 * L3 是真正有价值的一层：它决定了**被控机怎么解释我们发出去的每一个字节**。
 *
 * ============================================================================
 * ★ 不能无脑照抄 —— 必须"消毒"
 * ============================================================================
 * 真设备的配置描述符描述的是**它自己**的硬件：它有几个端点、包多大、
 * 间隔多少。我们的 USB 控制器不是一模一样的，照抄会**枚举失败**。
 * 枚举失败 = 被控机看不到任何键鼠 = 用户彻底无法操作。这是最坏的结果。
 *
 * 所以必须重写这几处：
 *
 * | 字段 | 处理 | 原因 |
 * |---|---|---|
 * | `bMaxPacketSize0` | 改成我们的 UEP0（64） | 我们控制器的 EP0 就是 64 |
 * | `bNumConfigurations` | 改成 1 | 我们只暴露一套配置 |
 * | 端点地址 `bEndpointAddress` | **重映射到我们的端点** | 真设备用 0x81/0x82，我们只有 EP1/EP2 |
 * | `wMaxPacketSize` | 钳到我们端点能承受的上限 | 真设备可能报 1024 |
 * | `bInterval` | 改成我们设的上报率 | 我们要能跑 8K（bInterval=1） |
 * | HID `wDescriptorLength` | 改成我们实际转发的报表长度 | 两者必须一致，否则枚举失败 |
 * | 我们填不了的字段 | **整份拒绝并回退** | 宁可回到自带描述符，也不能枚举失败 |
 *
 * ============================================================================
 * 失败即回退（fail-safe）
 * ============================================================================
 * `clone_finalize()` 返回 0 时，调用方**必须**用 `clone_fallback()` 回到
 * 自带描述符。任何异常都不允许让设备枚举不出来。
 */

#ifndef __HID_CLONE_H__
#define __HID_CLONE_H__

#include "app_cfg.h"
#include "hid_report_map.h"   /* clone_emit_plan_t 里的鼠标布局 */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 缓冲区上限（真设备描述符的实测范围） ----
 * 配置描述符：普通鼠标 ~34 字节，带 OUT 端点的键盘 ~60 字节，
 *             复合键鼠 ~100 字节。256 足够覆盖绝大多数真设备。 */
#define CLONE_CFG_MAX           1024u
/* 报表描述符：覆盖复杂多接口游戏外设与磁轴全键无冲键盘（≤ 1024 字节，与 Host Com_Buf 对齐）。 */
#define CLONE_REPORT_MAX        1024u

/* ---------------------------------------------------------------------------
 * 辅助（厂商）接口的报表描述符
 *
 * 为什么需要：厂商的配置软件会**打开厂商接口**，而它要先把该接口的 HID 报表
 * 描述符读走（GET_DESCRIPTOR(REPORT, wIndex=该接口号)）。我们原来只留了
 * 鼠标/键盘两份，厂商接口来问就吃 STALL —— 那个接口在 Windows 里就装不上，
 * 软件自然"认不出设备"。
 *
 * 做法与鼠标/键盘一样：**原样存、原样转发**，我们不为它合成数据。
 * 采用紧凑池（aux_pool）按实际字节排布：最多支持 6 个辅助接口，单份最高 1024 字节。
 * ------------------------------------------------------------------------- */
#define CLONE_AUX_RPT_SLOTS     6u      /* 最多支持 6 个厂商 HID 接口（与 Host 6 接口上限对齐） */
#define CLONE_AUX_RPT_MAX       1024u   /* 单个上限；超了就不存（宁可 STALL 也不截断） */
#define CLONE_AUX_POOL_MAX      1536u   /* 紧凑总池容量，避免 6×1024 稀疏浪费 SRAM */

/* ---------------------------------------------------------------------------
 * Windows 的 MS OS 描述符（字符串索引 0xEE）
 *
 * 为什么需要：很多游戏外设的**配置软件**不是通过 HID 打开设备的，而是通过
 * WinUSB —— 而 WinUSB 绑定靠的就是这两个东西：
 *   1) `GET_DESCRIPTOR(String, 0xEE)` 返回的"MSFT100"标记串（里面有厂商请求码）；
 *   2) 用那个请求码发一次控制传输（wIndex=4"扩展兼容 ID"），设备回一份
 *      兼容 ID（通常把接口声明成 "WINUSB"）。
 * 厂商驱动拿到这两样才会认为"这台设备我支持"。
 *
 * 做法同样是**抓真设备的原样内容、原样转发**，不猜不编：
 *   · 0xEE 字符串：枚举时额外要一次（我们的 S_STR 索引表只到 7，单独存）
 *   · 扩展兼容 ID：用 0xEE 里的厂商请求码，向真设备要一份存下来
 * ------------------------------------------------------------------------- */
#define CLONE_OS_COMPAT_MAX     256u    /* 扩展兼容 ID 描述符上限 */
#define CLONE_OS_STR_MAX        64u     /* 0xEE 字符串上限（标准只有 18 字节） */

/* ============================================================================
 * 端点预算
 * ============================================================================
 * CH32V407 有 UEP0~UEP15，我们只用很少几个。分配：
 *
 *   EP1 IN  / EP1 OUT  → 键盘（EP1 OUT 用于 LED）
 *   EP2 IN             → 鼠标
 *   EP3..EP7           → **辅助端点池**（★ 留给厂商自定义接口等）
 *
 * ★ 为什么必须有辅助端点池
 *
 *   游戏鼠标几乎都是复合设备：HID 鼠标接口 + **厂商自定义接口（0xFF）**。
 *   厂商接口存在的意义是给 G HUB/Synapse 做配置通道。
 *
 *   本固件不去代理那些厂商命令（目标场景不需要），但**描述符必须把它保留**：
 *   一旦把它删掉，克隆出来的设备就和真设备不一样了 —— 更重要的是，
 *   之前的实现遇到"没地方放的端点"会**整份拒绝克隆**，
 *   于是**所有游戏鼠标都克隆失败**，回退成假身份，游戏根本认不出来。
 *
 *   所以现在改成：把辅助端点放进池子里分配，**能声明就声明**。
 *   这些端点我们不主动收发，主机会一直拿到 NAK —— 这是完全合法的 USB 行为，
 *   主机不会因此枚举失败。
 */
#define CLONE_EP_KBD_IN         1u
#define CLONE_EP_MOUSE_IN       2u
#define CLONE_EP_KBD_OUT        1u

#define CLONE_AUX_EP_FIRST      3u      /* 辅助端点池起始编号 */
#define CLONE_AUX_EP_LAST       7u      /* 辅助端点池结束编号 */
#define CLONE_AUX_EP_COUNT      (CLONE_AUX_EP_LAST - CLONE_AUX_EP_FIRST + 1u)

/* ---- 消毒/拒绝原因 ---- */
#define CLONE_ERR_NONE          0u
#define CLONE_ERR_TOO_LONG      1u      /* 描述符超缓冲            */
#define CLONE_ERR_BAD_STRUCT    2u      /* 描述符结构非法          */
#define CLONE_ERR_TOO_MANY_IF   3u      /* 接口数超过我们能提供的  */
#define CLONE_ERR_TOO_MANY_EP   4u      /* 端点太多                */
#define CLONE_ERR_NO_DATA_EP    5u      /* 找不到可用的数据端点    */
#define CLONE_ERR_UNSUPPORTED   6u      /* 遇到了无法安全处理的项  */
#define CLONE_ERR_EP_POOL       7u      /* 辅助端点池也放不下了    */

/* ============================================================================
 * 字符串描述符
 * ============================================================================
 * 设备描述符里有三个**字符串索引**：
 *     byte 14  iManufacturer
 *     byte 15  iProduct
 *     byte 16  iSerialNumber
 * 真正的字符串内容不在设备描述符里 —— 主机要另外发
 *     GET_DESCRIPTOR(STRING, index)
 * 才能取到。索引 0 固定是"语言 ID 列表"。
 *
 * 克隆时我们把真设备的字符串**按原索引存下来**，主机来问就原样给回去，
 * 于是被控机看到的厂商名/产品名就是真的。
 *
 * 为什么必须"按索引"存：
 *   克隆后的设备描述符里索引值是**照抄真设备**的（不动它，改了就不忠实）。
 *   真设备用索引 2 放产品名，我们就必须能在索引 2 上给出那个产品名。
 *
 * 枚举时缓存首个语言的完整名称。未缓存的索引及其它语言由 EP0 向当前外设读取。
 */
#define CLONE_STR_MAX_LEN       254u    /* bLength includes the two-byte header */

typedef struct
{
    /* Packed [index, complete USB descriptor] records in capture order. */
    uint16_t used;
    uint8_t bytes[1408];
} clone_strings_t;

/**
 * @brief 端点映射结果：真设备的某个端点 → 我们的某个端点
 */
typedef struct
{
    uint8_t real_addr;          /* 真设备的 bEndpointAddress（含方向位） */
    uint8_t our_ep;             /* 我们的端点号（1..6）                  */
    uint8_t is_in;              /* 1 = IN，0 = OUT                       */
    /* 端点用途分类 */
#define CLONE_USAGE_NONE    0u  /* 保留/未用                     */
#define CLONE_USAGE_MOUSE   1u  /* 鼠标数据（我们主动发）          */
#define CLONE_USAGE_KBD     2u  /* 键盘数据（我们主动发）          */
#define CLONE_USAGE_AUX     3u  /* ★ 辅助端点：只声明，不收发      */

/**
 * 辅助（我们不发不收）中断端点的 bInterval 上限值。
 *
 * 高速中断端点的间隔 = 2^(bInterval-1) × 125us，bInterval = 16 → 约 4 秒。
 * 为什么要给辅助端点写最大值而不是"跟随我们的上报率"：
 *   我们只服务 EP1（键盘）/EP2（鼠标）。辅助接口上的端点虽然声明出去（保持
 *   设备描述符的完整性），但**永远不会有数据**。如果它也被写成 bInterval = 1，
 *   被控机会每 125us 来取一次、每次都超时 —— 每秒几千次，
 *   轻则日志刷屏，重则被 xHCI 判为 halt 把端点停掉。
 */
#define CLONE_AUX_INTERVAL_MAX  16u

    uint8_t  usage;             /* CLONE_USAGE_*                  */
    uint8_t  attr;              /* bmAttributes 低 2 位：0=控制 1=等时 2=批量 3=中断 */
    uint16_t mps;               /* 消毒后的 wMaxPacketSize（与实际描述符里的一致） */
} clone_ep_map_t;

/**
 * @brief 供"把端点真的配上"用的条目（见 dev_hid_arm_endpoints）
 */
typedef struct
{
    uint8_t  ep;                /* 我们的端点号 1..7（0 不出现；EP0 由厂商栈管） */
    uint8_t  is_in;
    uint8_t  attr;              /* 同上 */
    uint16_t mps;
    uint8_t  usage;             /* 我们是它发数据（鼠标/键盘）还是只让它 NAK（辅助） */
} clone_arm_t;



typedef struct
{
    uint8_t  valid;                             /* 1 = 克隆可用             */
    uint8_t  err;                               /* CLONE_ERR_*              */

    uint8_t  dev_desc[18];                      /* 消毒后的设备描述符       */
    uint8_t  cfg_desc[CLONE_CFG_MAX];           /* 消毒后的配置描述符       */
    uint16_t cfg_len;

    /* 真设备的报表描述符（原样转发） */
    uint8_t  rpt_mouse[CLONE_REPORT_MAX];
    uint16_t rpt_mouse_len;
    uint8_t  rpt_kbd[CLONE_REPORT_MAX];
    uint16_t rpt_kbd_len;

    /* 辅助（厂商）接口的报表描述符：按接口号存进紧凑池，原样转发（见 CLONE_AUX_RPT_SLOTS） */
    struct
    {
        uint8_t  used;
        uint8_t  iface;
        uint16_t len;
        uint16_t offset;
    } aux_rpt[CLONE_AUX_RPT_SLOTS];
    uint16_t aux_pool_used;
    uint8_t  aux_pool[CLONE_AUX_POOL_MAX];
    uint8_t  aux_rpt_count;

    /* MS OS 描述符：抓真设备的、原样转发（见 CLONE_OS_STR_MAX 的说明） */
    uint8_t  os_str[CLONE_OS_STR_MAX];
    uint16_t os_str_len;
    uint8_t  os_str_present;
    uint8_t  os_vendor_code;                    /* 从 0xEE 串里解析出来的厂商请求码 */
    uint8_t  os_compat[CLONE_OS_COMPAT_MAX];
    uint16_t os_compat_len;
    uint8_t  os_compat_present;

    /* 端点映射表 */
    clone_ep_map_t ep[8];
    uint8_t  ep_count;

    uint8_t source_speed;
    uint8_t report_roles_captured; /* Unrecognized interfaces must stay opaque, even if protocol=keyboard. */
    uint8_t mouse_iface,kbd_iface,mouse_iface_known,kbd_iface_known;
    uint8_t  has_mouse;                         /* 克隆里有鼠标接口         */
    uint8_t  has_kbd;                           /* 克隆里有键盘接口         */
    /* 字符串描述符（按索引；0 = 语言 ID） */
    clone_strings_t strings;
    uint8_t  str_missing_mask;                  /* 被设备描述符引用但没取到的索引位图 */

    uint8_t  keep_ep;                           /* ★ 1 = 端点地址尽量保真（透传模式） */
    uint8_t  kbd_iface_injected;                /* 补进去的键盘接口号（0 = 没补） */
    uint8_t  aux_in_used;                       /* 已占用的辅助 IN 端点数   */
    uint8_t  aux_out_used;                      /* 已占用的辅助 OUT 端点数  */
    uint8_t  vendor_if_count;                   /* 厂商/其他接口数（诊断用） */
    uint16_t vid;
    uint16_t pid;
} clone_ctx_t;

/**
 * @brief 给克隆补一个"我们自己的键盘接口"（当模板里没有键盘接口时）
 *
 * 为什么需要（2026-10-15 二轮审计）：克隆是"把真设备那份配置原样转发"，
 * 所以模板里有什么接口，被控机就只看到什么接口。**纯鼠标模板**（没有键盘接口）
 * 会带来一个哑掉的现象：我们仍然往 EP1 发键盘报表，但描述符里没有键盘接口，
 * 被控机**永远不会去轮询 EP1** —— 真键盘透传与键盘注入双双失声。
 *
 * 做法：往配置描述符**末尾**追加一组
 *   [接口描述符 + HID 描述符 + 端点描述符] = 25 字节，
 * 并把 bNumInterfaces +1、wTotalLength +25、接口号取"当前最大+1"、
 * 端点号取我们自己的键盘端点（EP1，若已被占用则拒绝）。
 * 新接口声明为 **boot 键盘**（类 3 / 子类 1 / 协议 1），HID 长度用**我们自己的**
 * 键盘报表描述符长度 —— 与 dev_hid_emit() 实际发的 8 字节 boot 报表严格一致。
 *
 * ★ 同时会把 c->rpt_kbd_len 清零：克隆里既然没有键盘接口，那份"真键盘的报表描述符"
 *   本来就不属于这份克隆（它是从**另一台设备**抓的），留着会被误用。
 *
 * @param ep         我们的键盘 IN 端点号（应为 CLONE_EP_KBD_IN = 1）
 * @param report_len 我们自己键盘报表描述符的长度（boot 键盘）
 * @param interval   端点上报间隔（bInterval）
 * @return 1 = 已补上（c->kbd_iface_injected 给出接口号）；0 = 补不了（空间/端点冲突）
 */
uint8_t clone_add_keyboard_iface(clone_ctx_t *c, uint8_t ep,
                                 uint16_t report_len, uint8_t interval);

/**
 * @brief 从消毒后的克隆里整理出"要配置哪些端点"
 * @param out 输出数组，cap 为容量
 * @return 条目数（0 = 没有可用信息，调用方别动硬件）
 */
uint8_t clone_build_arm_list(const clone_ctx_t *c, clone_arm_t *out, uint8_t cap);

/* ============================ 输入：真设备的描述符 ============================ */

/** 喂入真设备的设备描述符（18 字节） */
uint8_t clone_set_device_desc(clone_ctx_t *c, const uint8_t *d, uint16_t len);

/** 喂入真设备的配置描述符（整块，含接口/HID/端点） */
uint8_t clone_set_config_desc(clone_ctx_t *c, const uint8_t *d, uint16_t len);

/**
 * @brief 喂入真设备的 HID 报表描述符
 * @param kind 1 = 鼠标接口，2 = 键盘接口
 */
uint8_t clone_set_report_desc(clone_ctx_t *c, uint8_t kind,
                              const uint8_t *d, uint16_t len);

/**
 * @brief 存入一个字符串描述符
 * @param index 字符串索引（0 = 语言 ID 列表，必须提供）
 * @note  内容**原样存**（含前两字节 bLength/bDescriptorType），不做编码转换
 */
uint8_t clone_set_string(clone_ctx_t *c, uint8_t index,
                         const uint8_t *d, uint16_t len);

/**
 * @brief 存入某个**辅助（厂商）接口**的报表描述符（原样转发用）
 * @param iface 该接口的 bInterfaceNumber
 * @return 0 = 长度超上限 / 槽位已满（调用方不用管失败：那个接口就会 STALL）
 * @note  截断是**不能接受**的：半份报表描述符会让主机按错格式解析，
 *        比直接 STALL 更糟。所以超限就不存。
 */
uint8_t clone_set_aux_report_desc(clone_ctx_t *c, uint8_t iface,
                                  const uint8_t *d, uint16_t len);

/**
 * @brief 存入真设备的 MS OS "0xEE" 字符串描述符（原样）
 * @return 1 = 存下（且若格式合法，同时解析出厂商请求码）
 */
uint8_t clone_set_os_string(clone_ctx_t *c, const uint8_t *d, uint16_t len);

/**
 * @brief 存入真设备的 MS OS "扩展兼容 ID" 描述符（原样）
 */
uint8_t clone_set_os_compat(clone_ctx_t *c, const uint8_t *d, uint16_t len);

/** 取已存下的厂商请求码（0 = 没有/格式不对） */
uint8_t clone_get_os_vendor_code(const clone_ctx_t *c);

/**
 * @brief 从 0xEE 字符串里解析厂商请求码（纯函数，便于单测）
 *
 * MS OS 1.0 的格式：bLength=0x12、bDescriptorType=0x03、偏移 2..15 是 ASCII
 * "MSFT100"（UTF-16LE）、偏移 16 是 bMS_VendorCode、偏移 17 是填充 0。
 * 校验不通过返回 0（0 不是合法的厂商请求码）。
 */
uint8_t clone_parse_os_vendor_code(const uint8_t *d, uint16_t len);

/**
 * @brief 取某个辅助接口的报表描述符
 * @return 指针；没有则 NULL（调用方应回 STALL）
 */
const uint8_t *clone_get_aux_report_desc(const clone_ctx_t *c, uint8_t iface,
                                         uint16_t *len);

/**
 * @brief 取回某索引的字符串描述符
 * @return 指针；没有则返回 NULL
 */
const uint8_t *clone_get_string(const clone_ctx_t *c, uint8_t index, uint16_t *len);
const uint8_t *clone_string_for_language(const clone_ctx_t *c, uint8_t index, uint16_t language,
                                         uint16_t *length);
uint8_t clone_config_string_index(const uint8_t *descriptor);

/**
 * @brief 校验设备描述符引用的字符串索引是否都拿到了
 * @return 1 = 齐全；0 = 有缺失（细节记在 c->str_missing_mask，便于现场排查）
 * @note  缺失只写入诊断掩码，主机仍可请求实时读取。
 */
uint8_t clone_check_strings(clone_ctx_t *c);
uint8_t clone_serial_index(const clone_ctx_t *c);

/* ============================ 消毒与产出 ============================ */

/**
 * @brief 消毒并生成可用的克隆描述符
 * @param interval  我们要用的 bInterval（8K → 1）
 * @param serial_idx 我们自己的序列号字符串索引（避免与真设备冲突）
 * @return 1 = 克隆可用；0 = 不可用（**调用方必须回退**），原因在 c->err
 */
/**
 * @brief 消毒收尾
 * @param interval   写进中断端点的上报间隔；**0 = 不要碰**（保真模式，输出节奏跟着真设备）
 * @param serial_idx 设备描述符里 iSerialNumber 用哪个索引；**0 = 保持真设备的**（保真模式）
 *
 * ★ 这两个"0 = 不改"的语义是保真模式的基础：透传模式下一律传 0，
 *   于是描述符里除端点重映射之外什么都不动。端点是否保真由 c->keep_ep 决定
 *   （见 sanitize_endpoints）。
 */
uint8_t clone_finalize(clone_ctx_t *c, uint8_t interval, uint8_t serial_idx);

/**
 * @brief 从生效的克隆里取"鼠标接口的 IN 中断端点上报间隔"（bInterval）
 * @return 找到返回该值；没有鼠标接口返回 0
 *
 * 用途：透传模式下 TIM5 的节拍要**跟着真设备走**（真鼠标 1ms，我们就 1ms 发一次），
 * 而不是强推 8K —— 这就是"两个模式"在数据面的区别。
 */
uint8_t clone_mouse_interval(const clone_ctx_t *c);
uint8_t clone_primary_interval(const clone_ctx_t *c);

typedef struct
{
    uint32_t job;
    uint32_t start_us;
    uint32_t target_us;
    uint32_t last_us;
    uint8_t  frozen_polls;
} clone_ep0_pacer_t;

/**
 * @brief 透传模式下本地缓存描述符（DEVICE/CONFIG/REPORT/STRING/OS）的微秒级响应节流
 *
 * 目的：消除"缓存描述符 ~10us 秒回、透传请求 ~450us 返回"的双峰微秒时序特征，
 * 使本地缓存响应与下游外设真实总线 RTT（约 320~627us，按速率与包长线性叠加自然微帧抖动）保持一致；
 * 同时完全非阻塞（未到期时返回 0 → CC_REQUEST_PENDING，主循环照常轮询）。
 */
uint8_t clone_ep0_pace_ready(clone_ep0_pacer_t *p, uint32_t job, uint8_t source_speed,
                             uint16_t payload_bytes, uint32_t now_us);

/* ============================================================================
 * 克隆自洽性判定：这份克隆，我们**发得出**符合它的报表吗？
 * ============================================================================
 * 被控机是按"我们转发出去的那份描述符"解释我们发的报表的。所以描述符与数据
 * 必须对得上，否则现象是**鼠标乱飘 / 键盘幽灵按键**，而且不会有任何报错。
 *
 * 三个判据（任何一条不满足就必须拒绝克隆、回退到自带描述符）：
 *   · 真设备给了鼠标报表描述符 → 必须能解析出有效布局（否则合成不了）
 *   · 真键盘必须是 boot 形状（8 字节 = 64 位）；NKRO（16/32 字节）我们合成不了
 *   · 带 Report ID 可以 —— 发报表时在前面加那个 ID 字节即可
 *
 * 放在 hid_clone.c 里是为了**能被主机侧单元测试覆盖**（dev_hid.c 碰寄存器，
 * 主机上编译不了）。
 * ========================================================================== */

typedef struct
{
    uint8_t          ok;               /* 1 = 可以按这份克隆对外发报表 */
    uint8_t          map_valid;        /* 1 = 鼠标按 mouse_map 合成（否则用自带 4 字节） */
    uint8_t          kbd_uses_rid;     /* 1 = 键盘报表前要加 Report ID 字节 */
    uint8_t          kbd_rid;
    uint8_t          kbd_report_bytes; /* 键盘完整报表字节数（含可能的 Report ID） */
    hid_kbd_layout_t kbd_layout;       /* rpt_kbd_len != 0 时有效 */
    hid_mouse_map_t  mouse_map;        /* map_valid 时有效 */
} clone_emit_plan_t;

/**
 * @brief 判定克隆是否能"自洽地发出去"
 * @param c 已经 clone_finalize 成功的克隆上下文
 * @param plan 输出：该用什么格式发报表
 * @return 1 = 可以；0 = 不可以（调用方必须拒绝这份克隆）
 */
uint8_t clone_plan_emit(const clone_ctx_t *c, clone_emit_plan_t *plan);

/** 回到"不克隆"状态（valid = 0），调用方改用自带描述符 */
void clone_fallback(clone_ctx_t *c);

/* ============================ 查询 ============================ */

const char *clone_err_name(uint8_t err);

/**
 * @brief 真设备的某个用法对应我们哪个端点
 * @param usage 1 = 鼠标数据，2 = 键盘数据
 * @return 我们的端点号（1..6）；0 = 没有该用法
 */
uint8_t clone_ep_for_usage(const clone_ctx_t *c, uint8_t usage);

/** 真设备鼠标端点的方向是否为 IN（用于判断数据流出方向） */
uint8_t clone_has_mouse_in(const clone_ctx_t *c);

#ifdef __cplusplus
}
#endif
#endif /* __HID_CLONE_H__ */
