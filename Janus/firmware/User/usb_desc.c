/**
 * @file    usb_desc.c
 * @brief   复合键鼠描述符实现
 *
 * 描述符布局与官方 CompositeKM 一致，只做了"可写化"改造。
 * 字段含义对照 USB 2.0 规范第 9 章与 HID 1.11 规范。
 */

#include "usb_desc.h"
#include "bsp.h"      /* bsp_uid()：UID 的唯一读取点（也便于主机侧测试桩掉） */
#include <string.h>

/* ============================ 设备描述符 ============================ */

uint8_t Desc_Device[] =
{
    0x12,                       /* bLength              */
    0x01,                       /* bDescriptorType = DEVICE */
    0x00, 0x02,                 /* bcdUSB = 2.00        */
    0x00,                       /* bDeviceClass = 由接口定义 */
    0x00,                       /* bDeviceSubClass      */
    0x00,                       /* bDeviceProtocol      */
    DEF_USBD_UEP0_SIZE,         /* bMaxPacketSize0      */
    0x89, 0x11,                 /* idVendor  = 0x1189（运行期可改） */
    0x90, 0x88,                 /* idProduct = 0x8890（运行期可改） */
    0x29, 0x01,                 /* bcdDevice = 1.29 */
    0x01,                       /* iManufacturer        */
    0x02,                       /* iProduct             */
    0x03,                       /* iSerialNumber        */
    0x01,                       /* bNumConfigurations   */
};

#define DESC_DEV_VID_OFF        8u
#define DESC_DEV_PID_OFF        10u

/* ============================ 配置描述符集合 ============================ */

/**
 * 布局（共 0x3B = 59 字节）：
 *   配置(9) | 接口0键盘(9) | HID(9) | EP1(7) | 接口1鼠标(9) | HID(9) | EP2(7)
 * 注意 wTotalLength 若改动必须同步。
 */
uint8_t Desc_Config[] =
{
    /* ---------- 配置 ---------- */
    0x09,                       /* bLength                  */
    0x02,                       /* bDescriptorType = CONFIG */
    0x3B, 0x00,                 /* wTotalLength = 59        */
    0x02,                       /* bNumInterfaces = 2       */
    0x01,                       /* bConfigurationValue      */
    0x00,                       /* iConfiguration           */
    0xA0,                       /* bmAttributes: Bus Powered + Remote Wakeup */
    0x32,                       /* bMaxPower = 100mA        */

    /* ---------- 接口 0：键盘 ---------- */
    0x09,
    0x04,                       /* INTERFACE */
    0x00,                       /* bInterfaceNumber = 0     */
    0x00,                       /* bAlternateSetting        */
    0x01,                       /* bNumEndpoints = 1        */
    0x03,                       /* bInterfaceClass = HID    */
    0x01,                       /* bInterfaceSubClass = Boot */
    0x01,                       /* bInterfaceProtocol = Keyboard */
    0x00,                       /* iInterface               */

    /* HID 描述符（键盘） */
    0x09,
    0x21,                       /* HID */
    0x11, 0x01,                 /* bcdHID = 1.11 */
    0x00,                       /* bCountryCode  */
    0x01,                       /* bNumDescriptors */
    0x22,                       /* Report */
    0x3E, 0x00,                 /* wDescriptorLength = 62（须与 KeyRepDesc 长度一致） */

    /* 端点描述符（键盘 IN） */
    0x07,
    0x05,                       /* ENDPOINT */
    0x81,                       /* EP1 IN */
    0x03,                       /* Interrupt */
    0x08, 0x00,                 /* wMaxPacketSize = 8（HS 下也可用 8，报表本身只有 8 字节） */
    0x01,                       /* HS bInterval（运行期可改：1=8K, 4=1K） */

    /* ---------- 接口 1：鼠标 ---------- */
    0x09,
    0x04,
    0x01,                       /* bInterfaceNumber = 1     */
    0x00,
    0x01,
    0x03,                       /* HID */
    0x01,                       /* Boot */
    0x02,                       /* Protocol = Mouse */
    0x00,

    /* HID 描述符（鼠标） */
    0x09,
    0x21,
    0x11, 0x01,
    0x00,
    0x01,
    0x22,
    0x40, 0x00,                 /* wDescriptorLength; refreshed from array on init */

    /* 端点描述符（鼠标 IN） */
    0x07,
    0x05,
    0x82,                       /* EP2 IN */
    0x03,
    0x08, 0x00,                 /* wMaxPacketSize = 8（6 字节报表 + 余量） */
    0x01,                       /* bInterval（运行期可改） */
};

const uint16_t Desc_Config_Len = sizeof(Desc_Config);

/* ---- 偏移量计算（改布局必须同步这里） ----
 *   配置(0..8) | 接口0(9..17) | HID(18..26) | EP1(27..33) | 接口1(34..42)
 *   | HID(43..51) | EP2(52..58)          总长 59 = 0x3B
 * EP 描述符 7 字节：bLength, bType, bEndpointAddress, bmAttributes,
 *                   wMaxPacketSize(2), bInterval  ← bInterval 是第 7 字节
 */
#define DESC_CFG_KBD_INTERVAL_OFF   33u     /* 27 + 6 */
#define DESC_CFG_MOUSE_INTERVAL_OFF 58u     /* 52 + 6 */

/* HID 描述符里的 wDescriptorLength（报表描述符字节数）低位偏移 */
#define DESC_CFG_KBD_REPORT_LEN_OFF   25u   /* 18 + 7 */
#define DESC_CFG_MOUSE_REPORT_LEN_OFF 50u   /* 43 + 7 */

/* ============================ HID 报表描述符 ============================ */

/* 键盘：8 字节 —— mod(1) + reserved(1) + keys[6] */
const uint8_t Desc_Report_Keyboard[] =
{
    0x05, 0x01,                 /* Usage Page (Generic Desktop) */
    0x09, 0x06,                 /* Usage (Keyboard)             */
    0xA1, 0x01,                 /* Collection (Application)     */

    0x05, 0x07,                 /*   Usage Page (Key Codes)     */
    0x19, 0xE0,                 /*   Usage Min (224)            */
    0x29, 0xE7,                 /*   Usage Max (231)            */
    0x15, 0x00,                 /*   Logical Min (0)            */
    0x25, 0x01,                 /*   Logical Max (1)            */
    0x75, 0x01,                 /*   Report Size (1)            */
    0x95, 0x08,                 /*   Report Count (8)           */
    0x81, 0x02,                 /*   Input (Data,Var,Abs)  ← 修饰键 1 字节 */

    0x95, 0x01,                 /*   Report Count (1)           */
    0x75, 0x08,                 /*   Report Size (8)            */
    0x81, 0x01,                 /*   Input (Const)         ← 保留 1 字节 */

    0x95, 0x06,                 /*   Report Count (6)           */
    0x75, 0x08,                 /*   Report Size (8)            */
    0x15, 0x00,                 /*   Logical Min (0)            */
    0x25, 0x65,                 /*   Logical Max (101)          */
    0x05, 0x07,                 /*   Usage Page (Key Codes)     */
    0x19, 0x00,                 /*   Usage Min (0)              */
    0x29, 0x65,                 /*   Usage Max (101)            */
    0x81, 0x00,                 /*   Input (Data,Ary,Abs)  ← 6 个键槽 */

    0x05, 0x08,                 /*   Usage Page (LEDs)          */
    0x19, 0x01,                 /*   Usage Min (1)              */
    0x29, 0x05,                 /*   Usage Max (5)              */
    0x95, 0x05,                 /*   Report Count (5)           */
    0x75, 0x01,                 /*   Report Size (1)            */
    0x91, 0x02,                 /*   Output (Data,Var,Abs)  ← LED 状态（被控机下发）*/
    0x95, 0x01,                 /*   Report Count (1)           */
    0x75, 0x03,                 /*   Report Size (3)            */
    0x91, 0x01,                 /*   Output (Const)             */
    0xC0                        /* End Collection               */
};
const uint16_t Desc_Report_Keyboard_Len = sizeof(Desc_Report_Keyboard);

/* Report protocol: buttons(1), signed X/Y(2 each), signed wheel(1). */
const uint8_t Desc_Report_Mouse[] =
{
    0x05, 0x01,                 /* Usage Page (Generic Desktop) */
    0x09, 0x02,                 /* Usage (Mouse)                */
    0xA1, 0x01,                 /* Collection (Application)     */

    0x09, 0x01,                 /*   Usage (Pointer)            */
    0xA1, 0x00,                 /*   Collection (Physical)      */

    0x05, 0x09,                 /*     Usage Page (Buttons)     */
    0x19, 0x01,                 /*     Usage Min (1)            */
    0x29, 0x05,                 /*     Usage Max (5)   ← 左/右/中/侧1/侧2 */
    0x15, 0x00,                 /*     Logical Min (0)          */
    0x25, 0x01,                 /*     Logical Max (1)          */
    0x95, 0x05,                 /*     Report Count (5)         */
    0x75, 0x01,                 /*     Report Size (1)          */
    0x81, 0x02,                 /*     Input (Data,Var,Abs)     */

    0x95, 0x01,                 /*     Report Count (1)         */
    0x75, 0x03,                 /*     Report Size (3)  ← 补齐 1 字节 */
    0x81, 0x01,                 /*     Input (Const)            */

    0x05, 0x01,                 /*     Usage Page (Generic Desktop) */
    0x09, 0x30,                 /*     Usage (X)                */
    0x09, 0x31,                 /*     Usage (Y)                */
    0x16, 0x01, 0x80,           /*     Logical Min (-32767)     */
    0x26, 0xFF, 0x7F,           /*     Logical Max (32767)      */
    0x75, 0x10,                 /*     Report Size (16)         */
    0x95, 0x02,                 /*     Report Count (2)         */
    0x81, 0x06,                 /*     Input (Data,Var,Rel)     */
    0x09, 0x38,                 /*     Usage (Wheel)            */
    0x15, 0x81,                 /*     Logical Min (-127)       */
    0x25, 0x7F,                 /*     Logical Max (127)        */
    0x75, 0x08,                 /*     Report Size (8)          */
    0x95, 0x01,                 /*     Report Count (1)         */
    0x81, 0x06,                 /*     Input (Data,Var,Rel)     */

    0xC0,                       /*   End Collection             */
    0xC0                        /* End Collection               */
};
const uint16_t Desc_Report_Mouse_Len = sizeof(Desc_Report_Mouse);

/* ============================ 字符串描述符 ============================ */

const uint8_t Desc_String_LangID[] = { 0x04, 0x03, 0x09, 0x04 };   /* 0x0409 = en-US */

const uint8_t Desc_String_Manufacturer[] =
{
    0x0A, 0x03,
    'K', 0, 'M', 0, '0', 0, '2', 0
};

const uint8_t Desc_String_Product[] =
{
    0x12, 0x03,
    'K', 0, 'M', 0, '0', 0, '2', 0, ' ', 0, 'H', 0, 'I', 0, 'D', 0
};

uint8_t Desc_String_Serial[DESC_STRING_SERIAL_LEN];

/* 设备限定符描述符（高速设备在特定主机行为下会被索取）。
 * 最小合法值：bLength=10, bDescriptorType=6, bcdUSB=0x0200,
 *             bDeviceClass/SubClass/Protocol=0, bMaxPacketSize0=64,
 *             bNumConfigurations=1, bReserved=0 */
const uint8_t Desc_Qualifier[10] =
{
    0x0A, 0x06, 0x00, 0x02, 0x00, 0x00, 0x00,
    DEF_USBD_UEP0_SIZE, 0x01, 0x00
};

const uint8_t *usb_desc_get_string(uint8_t index, uint16_t *len)
{
    const uint8_t *p = NULL;
    uint16_t       n = 0u;

    switch (index)
    {
    case DESC_STR_IDX_LANGID:
        p = Desc_String_LangID;  n = sizeof(Desc_String_LangID);  break;
    case DESC_STR_IDX_MFR:
        p = Desc_String_Manufacturer; n = sizeof(Desc_String_Manufacturer); break;
    case DESC_STR_IDX_PRODUCT:
        p = Desc_String_Product; n = sizeof(Desc_String_Product); break;
    case DESC_STR_IDX_SERIAL:
        p = Desc_String_Serial;  n = DESC_STRING_SERIAL_LEN;      break;
    default:
        return NULL;
    }

    if (p == NULL || n == 0u || n > 255u) { return NULL; }
    if (len) { *len = n; }
    return p;
}

/* ============================ 按接口号查询 ============================ */

uint8_t usb_desc_iface_protocol(const uint8_t *cfg, uint16_t cfg_len, uint8_t iface_num)
{
    uint16_t off = 0u;
    uint8_t  cur = 0xFFu;               /* 当前正在看的接口号 */

    if (cfg == NULL || cfg_len < 9u) { return 0xFFu; }

    while ((uint32_t)off + 2u <= (uint32_t)cfg_len)
    {
        const uint8_t blen  = cfg[off];
        const uint8_t btype = cfg[off + 1u];

        if (blen < 2u || (uint32_t)off + blen > (uint32_t)cfg_len) { break; }

        if (btype == 0x04u && blen >= 9u)                    /* INTERFACE */
        {
            cur = cfg[off + 2u];                             /* bInterfaceNumber */
            if (cur == iface_num) { return cfg[off + 7u]; }  /* bInterfaceProtocol */
        }

        off = (uint16_t)(off + blen);
    }
    return 0xFFu;                       /* 没有这个接口 */
}

uint8_t usb_desc_iface_number_at(const uint8_t *cfg, uint16_t cfg_len,
                                 uint8_t idx, uint8_t *iface_num)
{
    uint16_t off = 0u;
    uint8_t  seen = 0u;

    if (cfg == NULL || cfg_len < 9u) { return 0u; }

    while ((uint32_t)off + 2u <= (uint32_t)cfg_len)
    {
        const uint8_t blen  = cfg[off];
        const uint8_t btype = cfg[off + 1u];

        if (blen < 2u || (uint32_t)off + blen > (uint32_t)cfg_len) { break; }

        if (btype == 0x04u && blen >= 9u)                  /* INTERFACE */
        {
            if (seen == idx)
            {
                if (iface_num) { *iface_num = cfg[off + 2u]; }
                return 1u;
            }
            seen++;
        }

        off = (uint16_t)(off + blen);
    }
    return 0u;
}

const uint8_t *usb_desc_hid_desc_for_iface(const uint8_t *cfg, uint16_t cfg_len,
                                           uint8_t iface_num, uint16_t *len)
{
    uint16_t off = 0u;
    uint8_t  seen = 0u;                 /* 是否已经进到目标接口 */

    if (cfg == NULL || cfg_len < 9u) { if (len) { *len = 0u; } return NULL; }

    while ((uint32_t)off + 2u <= (uint32_t)cfg_len)
    {
        const uint8_t blen  = cfg[off];
        const uint8_t btype = cfg[off + 1u];
        if (blen < 2u || (uint32_t)off + blen > (uint32_t)cfg_len) { break; }

        if (btype == 0x04u && blen >= 9u)
        {
            /* 接口项：判断是不是目标接口（是 → 之后遇到的 HID 项才算它的） */
            seen = (uint8_t)((cfg[off + 2u] == iface_num) ? 1u : 0u);
        }
        else if (seen && btype == 0x21u && blen >= 9u)        /* HID，且属于目标接口 */
        {
            if (len) { *len = blen; }
            return &cfg[off];
        }

        /* 注意：这里不需要"离开接口"的判断 —— 下一个 INTERFACE 项会把 seen 清掉 */

        off = (uint16_t)(off + blen);
    }

    if (len) { *len = 0u; }
    return NULL;
}

/* ============================ 运行期配置 ============================ */

void usb_desc_set_vidpid(uint16_t vid, uint16_t pid)
{
    Desc_Device[DESC_DEV_VID_OFF]     = (uint8_t)(vid & 0xFFu);
    Desc_Device[DESC_DEV_VID_OFF + 1] = (uint8_t)(vid >> 8);
    Desc_Device[DESC_DEV_PID_OFF]     = (uint8_t)(pid & 0xFFu);
    Desc_Device[DESC_DEV_PID_OFF + 1] = (uint8_t)(pid >> 8);
}

void usb_desc_get_vidpid(uint16_t *vid, uint16_t *pid)
{
    *vid = (uint16_t)(Desc_Device[DESC_DEV_VID_OFF] |
                      ((uint16_t)Desc_Device[DESC_DEV_VID_OFF + 1] << 8));
    *pid = (uint16_t)(Desc_Device[DESC_DEV_PID_OFF] |
                      ((uint16_t)Desc_Device[DESC_DEV_PID_OFF + 1] << 8));
}

void usb_desc_set_interval(uint8_t interval)
{
    if (interval == 0u) { interval = 1u; }
    Desc_Config[DESC_CFG_KBD_INTERVAL_OFF]   = interval;
    Desc_Config[DESC_CFG_MOUSE_INTERVAL_OFF] = interval;
}

void usb_desc_sync_report_lengths(void)
{
    /* 用 sizeof() 回填两个 wDescriptorLength 字段。
     * 这样可以放心地改报表描述符而不会忘记同步长度字段 —— 这是
     * 手写描述符最容易出错的地方（长度不匹配会导致端点/接口枚举失败）。 */
    uint16_t klen = (uint16_t)sizeof(Desc_Report_Keyboard);
    uint16_t mlen = (uint16_t)sizeof(Desc_Report_Mouse);

    Desc_Config[DESC_CFG_KBD_REPORT_LEN_OFF]     = (uint8_t)(klen & 0xFFu);
    Desc_Config[DESC_CFG_KBD_REPORT_LEN_OFF + 1] = (uint8_t)(klen >> 8);
    Desc_Config[DESC_CFG_MOUSE_REPORT_LEN_OFF]     = (uint8_t)(mlen & 0xFFu);
    Desc_Config[DESC_CFG_MOUSE_REPORT_LEN_OFF + 1] = (uint8_t)(mlen >> 8);
}

void usb_desc_build_serial(void)
{
    /* 用芯片 96 位唯一 ID（UID）生成 24 位十六进制序列号。
     * 目的：两个板子插在同一台被控机上时序列号不冲突（否则 Windows 会认成同一个设备）。
     *
     * ★ UID 的读取走 bsp_uid()（唯一一处读 0x1FFFF7E8 的地方）：
     *   原来这里又抄了一份地址 —— 两处各自维护同一组魔数，谁改了都不会有人发现。
     *   走 bsp_uid() 还有个好处：**主机侧单元测试可以桩掉它**，
     *   于是"序列号怎么生成"这件事终于能被测到（本文件不碰任何寄存器）。 */
    uint32_t parts[SERIAL_WORDS];
    static const char hex[] = "0123456789ABCDEF";
    uint8_t  i, n = 0u;

    bsp_uid(parts);

    Desc_String_Serial[n++] = 0u;                       /* bLength：最后按实际回填 */
    Desc_String_Serial[n++] = 0x03;                     /* STRING  */

    /* ★ 循环的字符数**直接由常量推导**（SERIAL_WORDS × SERIAL_NIBBLES_PER_WORD），
     *   长度也由同一组常量推导 → 两者不可能对不上。
     *   下面那道边界判断只是纵深防御（正常永远不触发）。 */
    for (i = 0u; i < SERIAL_WORDS; i++)
    {
        int8_t s;
        for (s = (int8_t)(SERIAL_NIBBLES_PER_WORD * 4u - 4u); s >= 0; s -= 4)
        {
            if ((uint16_t)(n + 2u) > DESC_STRING_SERIAL_LEN) { break; }
            Desc_String_Serial[n++] = (uint8_t)hex[(parts[i] >> s) & 0x0Fu];
            Desc_String_Serial[n++] = 0x00;
        }
    }

    /* ★ 长度按**实际写入**回填：声明与内容永远自洽（原来声明 26、实际写 50） */
    Desc_String_Serial[0] = (uint8_t)n;
}
