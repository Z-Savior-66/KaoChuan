/**
 * @file    usb_desc.h
 * @brief   复合键鼠（Keyboard + Mouse）USB 设备描述符
 *
 * 结构依据 WCH 官方例程 USBHS/Device/CompositeKM/User/usb_desc.c：
 *   · **两个接口**，各自独立的 HID 报表描述符，**不使用 Report ID**
 *     接口 0 = 键盘（SubClass 1 / Protocol 1 / EP1 IN）
 *     接口 1 = 鼠标（SubClass 1 / Protocol 2 / EP2 IN）
 *     Windows 会把 kbdhid 绑到接口 0、mouhid 绑到接口 1，键盘鼠标各自独立工作。
 *
 *   · 与 TinyUSB/ESP32 那类"只能单 HID 接口、必须用 Report ID 区分"的方案不同，
 *     CH32V407 的 USBHS 没有接口数量限制，所以用最标准的双接口写法，
 *     兼容性和被控机识别率都最好。
 *
 * 本文件相对官方例程的三处改动：
 *   1. 描述符放在**可写数组**里，运行期可改 bInterval（8K/4K/2K/1K 切换）
 *   2. 支持运行期替换 VID/PID（设备身份克隆）
 *   3. 端点包长按高速模式取值，保证 8K 下不成为瓶颈
 */

#ifndef __USB_DESC_H__
#define __USB_DESC_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEF_USBD_UEP0_SIZE      64u
/* DEF_USBD_HS_PACK_SIZE 统一在下面的"报文包长"一节定义（曾经在这里
 * 重复定义一次，值相同、合法但是噪声 —— 2026-10-15 清理）。 */


/* ============================================================================
 * 与官方 USB 设备栈的接口契约
 * ============================================================================
 * 官方的 ch32v407_usbhs_device.c 通过下列宏名/数组名访问描述符。
 * 本固件的描述符命名更清楚（Desc_*），为了**不改动 vendor 文件**，
 * 这里提供一组兼容别名与长度宏，把两边接上。
 *
 * 需要这套接线的证据：
 *   把 vendor 的 ch32v407_usbhs_device.c 拿来语法检查，会报
 *   「use of undeclared identifier 'DEF_USB_EP1_HS_SIZE'」等 —— 
 *   说明该文件依赖 usb_desc.h 提供端点尺寸与描述符长度。
 */

/* ---- 报文包长（高速 / 全速 / 低速） ---- */
#define DEF_USBD_HS_PACK_SIZE       512u    /* 高速 bulk/interrupt 最大包长 */
#define DEF_USBD_FS_PACK_SIZE       64u     /* 全速最大包长                  */
#define DEF_USBD_LS_PACK_SIZE       64u     /* 低速最大包长                  */
#define DEF_USBD_HS_ISO_PACK_SIZE   1024u
#define DEF_USBD_FS_ISO_PACK_SIZE   1023u

/* ---- 端点尺寸：EP1 = 键盘，EP2 = 鼠标，其余保留给将来 ---- */
#define DEF_USB_EP1_HS_SIZE         DEF_USBD_HS_PACK_SIZE
#define DEF_USB_EP2_HS_SIZE         DEF_USBD_HS_PACK_SIZE
#define DEF_USB_EP3_HS_SIZE         DEF_USBD_HS_PACK_SIZE
#define DEF_USB_EP4_HS_SIZE         DEF_USBD_HS_PACK_SIZE
#define DEF_USB_EP5_HS_SIZE         DEF_USBD_HS_PACK_SIZE
#define DEF_USB_EP6_HS_SIZE         DEF_USBD_HS_PACK_SIZE
#define DEF_USB_EP1_FS_SIZE         DEF_USBD_FS_PACK_SIZE
#define DEF_USB_EP2_FS_SIZE         DEF_USBD_FS_PACK_SIZE
#define DEF_USB_EP3_FS_SIZE         DEF_USBD_FS_PACK_SIZE
#define DEF_USB_EP4_FS_SIZE         DEF_USBD_FS_PACK_SIZE
#define DEF_USB_EP5_FS_SIZE         DEF_USBD_FS_PACK_SIZE
#define DEF_USB_EP6_FS_SIZE         DEF_USBD_FS_PACK_SIZE

/* ---- 版本 ---- */
#define DEF_FILE_VERSION            0x01u
#define DEF_IC_PRG_VER              DEF_FILE_VERSION

/* ---- 描述符数组兼容别名（vendor 栈认这些名字） ---- */
#define MyDevDescr                  Desc_Device
#define MyCfgDescr                  Desc_Config
#define MyLangDescr                 Desc_String_LangID
#define MyManuInfo                  Desc_String_Manufacturer
#define MyProdInfo                  Desc_String_Product
#define MySerNumInfo                Desc_String_Serial
#define MyQuaDesc                   Desc_Qualifier
#define KeyRepDesc                  Desc_Report_Keyboard
#define MouseRepDesc                Desc_Report_Mouse

/* ---- 描述符长度（vendor 栈逐项取值） ---- */
#define DEF_USBD_DEVICE_DESC_LEN    ( (uint16_t)Desc_Device[ 0 ] )
#define DEF_USBD_CONFIG_DESC_LEN    ( (uint16_t)Desc_Config[ 2 ] + \
                                      ( (uint16_t)Desc_Config[ 3 ] << 8 ) )
/* 注意：这里不能用 sizeof()。
 * 头文件里这两个数组是 `extern const uint8_t X[]`（不完整类型），
 * 在该翻译单元里 sizeof 会报 "invalid application of 'sizeof' to an
 * incomplete type"。改用 .c 里实测出来的长度常量。 */
#define DEF_USBD_REPORT_DESC_LEN_KB ( Desc_Report_Keyboard_Len )
#define DEF_USBD_REPORT_DESC_LEN_MS ( Desc_Report_Mouse_Len )
#define DEF_USBD_LANG_DESC_LEN      ( (uint16_t)Desc_String_LangID[ 0 ] )
#define DEF_USBD_MANU_DESC_LEN      ( (uint16_t)Desc_String_Manufacturer[ 0 ] )
#define DEF_USBD_PROD_DESC_LEN      ( (uint16_t)Desc_String_Product[ 0 ] )
#define DEF_USBD_SN_DESC_LEN        ( (uint16_t)Desc_String_Serial[ 0 ] )
#define DEF_USBD_QUALFY_DESC_LEN    ( (uint16_t)Desc_Qualifier[ 0 ] )
#define DEF_USBD_BOS_DESC_LEN       0u
#define DEF_USBD_FS_OTH_DESC_LEN    0u
#define DEF_USBD_HS_OTH_DESC_LEN    0u

/* ---- 本固件自身使用的名字（比 My* 更清楚，保留对外） ---- */
#define DESC_REPORT_KB_LEN          ( Desc_Report_Keyboard_Len )
#define DESC_REPORT_MS_LEN          ( Desc_Report_Mouse_Len )

/* ---- 设备限定符描述符（USB 2.0 低速设备才需要，此处给最小合法值） ---- */
extern const uint8_t Desc_Qualifier[10];

/* ============================ 描述符数组 ============================ */

/** 设备描述符（可写：VID/PID 可运行期替换） */
extern uint8_t Desc_Device[];
/** 配置描述符集合：配置 + 接口0 + HID + EP + 接口1 + HID + EP（可写：bInterval 可改） */
extern uint8_t Desc_Config[];
extern const uint16_t Desc_Config_Len;

/** 报表描述符（只读） */
extern const uint8_t Desc_Report_Keyboard[];
extern const uint16_t Desc_Report_Keyboard_Len;
extern const uint8_t Desc_Report_Mouse[];
extern const uint16_t Desc_Report_Mouse_Len;

/** 字符串描述符（厂商/产品可为常量；序列号运行期生成） */
extern const uint8_t Desc_String_LangID[];
extern const uint8_t Desc_String_Manufacturer[];
extern const uint8_t Desc_String_Product[];

/** 序列号字符串描述符（运行期由芯片唯一 ID 生成，避免两设备序列号冲突） */
extern uint8_t Desc_String_Serial[];
/* 序列号字符串描述符：96 位 UID → **24** 个十六进制字符，
 * 每个字符在 UTF-16 字符串描述符里占 2 字节，加 2 字节头 = 50 字节。
 *
 * ★★ 2026-10-15 二轮审计抓到的越界写：
 *   这里原来写 26（= 12 个字符），而 usb_desc_build_serial() 的循环按
 *   "3 个字 × 8 个 nibble = 24 个字符" 写了 **50 字节** ——
 *   也就是每次开机都往 Desc_String_Serial[26] 之后**越界写 24 字节**，
 *   踩到紧邻的其它全局变量（具体是谁取决于链接顺序）。
 *   而且 bLength 声明 26、实际写 50，描述符自带矛盾。
 *   现在把长度改成与实际一致（50），并给循环加了边界保护 + 回填 bLength。 */
/* ★ 长度**由字符数推导**，而不是各写一个数：
 *   字符数 = UID 的字数 × 每字 nibble 数。这样"循环想写多少"和
 *   "数组有多大"不可能对不上（原来就是这两处各写了一个数，差了 24 字节）。 */
#define SERIAL_WORDS            3u                          /* UID = 96 位 = 3 个 32 位字 */
#define SERIAL_NIBBLES_PER_WORD 8u                          /* 每字 8 个十六进制字符 */
#define SERIAL_HEX_CHARS        (SERIAL_WORDS * SERIAL_NIBBLES_PER_WORD)   /* = 24 */
#define DESC_STRING_SERIAL_LEN  (2u + (SERIAL_HEX_CHARS * 2u))             /* = 50 */

/* 一致性/合法性检查：
 *   · 描述符长度必须容纳"全部 nibble"（否则截断；写多了就是越界）
 *   · 字符串描述符 bLength 上限 255 */
#if ((DESC_STRING_SERIAL_LEN) != (2u + (SERIAL_WORDS * SERIAL_NIBBLES_PER_WORD * 2u)))
#error "DESC_STRING_SERIAL_LEN 与 SERIAL_WORDS/NIBBLES 不一致"
#endif
#if ((DESC_STRING_SERIAL_LEN) < 4u || (DESC_STRING_SERIAL_LEN) > 255u)
#error "序列号字符串描述符长度必须落在 4..255"
#endif

/* ============================ 配置接口 ============================ */

/** 覆盖设备描述符里的 idVendor / idProduct */
void usb_desc_set_vidpid(uint16_t vid, uint16_t pid);

/** 覆盖配置描述符里两个 HID 中断端点的 bInterval */
void usb_desc_set_interval(uint8_t interval);

/** 从芯片唯一 ID 生成序列号描述符（上电初始化时调一次） */
void usb_desc_build_serial(void);

/** 返回当前生效的 VID/PID */
void usb_desc_get_vidpid(uint16_t *vid, uint16_t *pid);

/** 用 sizeof() 回填配置描述符里的两个 wDescriptorLength 字段（初始化时必须调一次） */
void usb_desc_sync_report_lengths(void);

/* ============================ 字符串表（按索引） ============================
 * 设备描述符里 iManufacturer/iProduct/iSerialNumber 是**索引**，
 * 主机要用 GET_DESCRIPTOR(STRING, index) 才能取到内容。
 * 所以固件必须提供"按索引取值"的入口 —— 不管是自带的还是克隆来的。
 *
 * 索引约定（与 Desc_Device 里填的一致）：
 *   0 = 语言 ID 列表
 *   1 = 厂商名
 *   2 = 产品名
 *   3 = 序列号
 */
#define DESC_STR_IDX_LANGID     0u
#define DESC_STR_IDX_MFR        1u
#define DESC_STR_IDX_PRODUCT    2u
#define DESC_STR_IDX_SERIAL     3u

/**
 * @brief 取自带字符串描述符
 * @return 指针；索引不存在返回 NULL
 */
const uint8_t *usb_desc_get_string(uint8_t index, uint16_t *len);

/* ============================================================================
 * 按"接口号"查配置描述符里的信息（2026-10-15 二轮审计补）
 * ============================================================================
 * 为什么需要：官方设备栈处理 GET_DESCRIPTOR(HID/REPORT) 时给的是
 * **接口号**（wIndex），而它原来假设"接口 0 = 键盘、接口 1 = 鼠标"。
 * 这个假设只对我们自带的布局成立 —— 克隆之后接口编号来自真设备
 * （鼠标可能是接口 1、键盘是接口 2、还夹着厂商接口），
 * 按"协议"去猜就会把键盘的 HID 描述符答给鼠标那个接口。
 * 所以这里按接口号查：先拿到这个接口的 bInterfaceProtocol，再决定它是谁。
 * ========================================================================== */

/** 接口的协议号（1 = 键盘、2 = 鼠标、0 = 其它）；找不到该接口返回 0xFF */
uint8_t usb_desc_iface_protocol(const uint8_t *cfg, uint16_t cfg_len, uint8_t iface_num);

/** 该接口的 HID 描述符（9 字节）；该接口不是 HID（或没有 HID 描述符）返回 NULL */
const uint8_t *usb_desc_hid_desc_for_iface(const uint8_t *cfg, uint16_t cfg_len,
                                          uint8_t iface_num, uint16_t *len);

/**
 * @brief 取第 idx 个接口描述符的**接口号**（idx 从 0 开始，按描述符出现顺序）
 * @return 1 = 找到（*iface_num 有效）；0 = 没有第这么多接口
 *
 * 为什么需要：厂商主机栈的 `HostCtl[].Interface[]` 里**没有 bInterfaceNumber**，
 * 只有顺序；而我们的回调是按这个顺序被调的。要把它映射回"接口号"（设备栈给的是
 * 接口号）就得回配置描述符里数一数第 idx 个接口是谁。
 */
uint8_t usb_desc_iface_number_at(const uint8_t *cfg, uint16_t cfg_len,
                                 uint8_t idx, uint8_t *iface_num);

#ifdef __cplusplus
}
#endif
#endif /* __USB_DESC_H__ */
