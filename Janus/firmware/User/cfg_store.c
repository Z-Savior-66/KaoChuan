/**
 * @file    cfg_store.c
 * @brief   运行参数持久化实现
 *
 * 存储结构：Flash 末页（CFG_FLASH_ADDR），魔数 + 版本 + 数据 + CRC16。
 * 校验用 proto_crc16（与协议同一算法，不引入第二套实现）。
 *
 * 安全原则：**任何异常都回默认值**，宁可丢配置也不能让设备起不来。
 */

#include "cfg_store.h"
#include "state.h"
#include "proto.h"
#include "dispatch.h"
#include "dev_hid.h"    /* 工作模式也要持久化（dev_hid_get/set_mode） */
#include <string.h>

void link_log(const char *fmt, ...);
void link_serial_set_baud(uint32_t baud);
uint32_t link_serial_get_baud(void);
void link_eth_reconfigure(const uint8_t ip[4], const uint8_t gw[4],
                          const uint8_t mask[4], uint16_t port);
void link_eth_get_config(uint8_t ip[4], uint8_t gw[4], uint8_t mask[4], uint16_t *port);
void dev_hid_set_rate(uint8_t rate);
void safety_set_fault(uint8_t code);

#define CFG_PAGE_SIZE       4096u

#ifdef _MSC_VER
#pragma pack(push, 1)
#endif
typedef struct __attribute__((packed))
{
    uint32_t magic;
    uint16_t version;
    uint16_t size;              /* 数据区字节数（用于 CRC） */

    uint8_t  pass_mode;
    uint8_t  rate;
    uint8_t  smooth_on;
    uint8_t  smooth_steps;
    uint8_t  smooth_maxstep;
    uint8_t  ident_mode;
    /* ★ 工作模式（性能/透传）—— 放在**原来的保留字节**里：
     *   结构体大小不变 → 旧固件存下的配置 CRC 依然有效，
     *   升级后不会"设置全丢"（否则用户会莫名其妙回到默认值）。 */
    uint8_t  mode;
    uint8_t  pad0;

    uint16_t inject_timeout_ms;
    uint16_t kbd_hold_guard_ms;

    uint32_t uart_baud;

    uint8_t  ip[4];
    uint8_t  gw[4];
    uint8_t  mask[4];
    uint16_t net_port;
    uint8_t  pad1[2];

    uint16_t crc;               /* 覆盖 magic..pad1 之前的数据区 */
} cfg_blob_t;
#ifdef _MSC_VER
#pragma pack(pop)
#endif

/* ★ 布局必须**一个字节都不能变**：变了以后旧配置的 size/CRC 就对不上，
 *   用户升级固件后设置全丢（虽然会 fail-safe 回默认值，但那是"静默丢设置"）。 */
_Static_assert(sizeof(cfg_blob_t) == 42u, "cfg_blob_t 布局变了：旧配置会失效");

static uint8_t s_valid;

/* ============================ 低层 Flash ============================ */

static void flash_write_words(uint32_t addr, const uint8_t *data, uint16_t len)
{
    uint16_t i;
    uint32_t w;
    uint16_t n = (uint16_t)((len + 3u) / 4u);

    for (i = 0; i < n; i++)
    {
        uint8_t b[4] = {0xFFu, 0xFFu, 0xFFu, 0xFFu};
        uint16_t k;
        for (k = 0; k < 4u; k++)
        {
            uint16_t off = (uint16_t)(i * 4u + k);
            if (off < len) { b[k] = data[off]; }
        }
        w = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
            ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
        FLASH_ProgramWord(addr + i * 4u, w);
    }
}

/* ============================ 默认值 ============================ */

static void cfg_set_defaults(cfg_blob_t *c)
{
    memset(c, 0, sizeof(*c));
    c->magic   = CFG_FLASH_MAGIC;
    c->version = FW_VERSION;
    c->size    = (uint16_t)(sizeof(cfg_blob_t) - 4u);   /* 不含 crc 字段 */

    c->pass_mode         = PASS_BOTH;
    c->rate              = HID_RATE_DEFAULT;
    c->smooth_on         = SMOOTH_DEFAULT_ON;
    c->smooth_steps      = SMOOTH_STEPS_DEFAULT;
    c->smooth_maxstep    = SMOOTH_MAXSTEP_DEFAULT;
    c->ident_mode        = IDENT_DEFAULT;
    c->mode              = MODE_DEFAULT;
    c->inject_timeout_ms = INJECT_IDLE_TIMEOUT_MS;
    c->kbd_hold_guard_ms = KBD_HOLD_GUARD_MS;
    c->uart_baud         = UART_BAUD_DEFAULT;

    {
        static const uint8_t ip[4]   = NET_IP_DEFAULT;
        static const uint8_t gw[4]   = NET_GW_DEFAULT;
        static const uint8_t mask[4] = NET_MASK_DEFAULT;
        memcpy(c->ip, ip, 4);
        memcpy(c->gw, gw, 4);
        memcpy(c->mask, mask, 4);
    }
    c->net_port = NET_PORT_DEFAULT;
}

/* ============================ 校验 ============================ */

static uint8_t cfg_checksum_ok(const cfg_blob_t *c)
{
    uint16_t crc;
    if (c->magic != CFG_FLASH_MAGIC) { return 0u; }
    if (c->size == 0u || c->size > sizeof(cfg_blob_t)) { return 0u; }
    crc = proto_crc16((const uint8_t *)c, (uint32_t)c->size);
    return (crc == c->crc) ? 1u : 0u;
}

/* ============================ 对外 ============================ */

uint8_t cfg_store_valid(void)
{
    return s_valid;
}

void cfg_store_apply(void)
{
    cfg_blob_t c;
    uint8_t    i;

    memcpy(&c, (const void *)CFG_FLASH_ADDR, sizeof(c));

    if (!cfg_checksum_ok(&c))
    {
        /* 首次上电或数据损坏：用默认值运行，不写 Flash
         *（避免每次上电都擦写，延长寿命） */
        cfg_set_defaults(&c);
        s_valid = 0u;
        link_log("cfg: use defaults");
    }
    else
    {
        s_valid = 1u;
        link_log("cfg: loaded v%u", (unsigned)c.version);
    }

    /* 把配置写进运行时 */
    g_cfg.pass_mode         = c.pass_mode;
    g_cfg.rate              = c.rate;
    g_cfg.smooth_on         = c.smooth_on;
    g_cfg.smooth_steps      = (c.smooth_steps == 0u) ? 1u : c.smooth_steps;
    g_cfg.smooth_maxstep    = (c.smooth_maxstep == 0u) ? SMOOTH_MAXSTEP_DEFAULT
                                                       : c.smooth_maxstep;
    g_cfg.ident_mode        = c.ident_mode;
    if (g_cfg.ident_mode > IDENT_CLONE) { g_cfg.ident_mode = IDENT_DEFAULT; }
    g_cfg.inject_timeout_ms = c.inject_timeout_ms;
    g_cfg.kbd_hold_guard_ms = c.kbd_hold_guard_ms;

    /* 合法性夹紧 —— 配置文件可能来自旧固件或被手工改过 */
    if (g_cfg.pass_mode > PASS_OFF) { g_cfg.pass_mode = PASS_BOTH; }
    if (g_cfg.rate > RATE_8K)       { g_cfg.rate = HID_RATE_DEFAULT; }
    if (g_cfg.smooth_steps > SMOOTH_STEPS_MAX) { g_cfg.smooth_steps = 1u; }
    if (g_cfg.inject_timeout_ms > INJECT_IDLE_TIMEOUT_MAX)
    {
        g_cfg.inject_timeout_ms = INJECT_IDLE_TIMEOUT_MS;
    }

    dispatch_set_inject_timeout(g_cfg.inject_timeout_ms);

    link_serial_set_baud((c.uart_baud >= UART_BAUD_MIN && c.uart_baud <= UART_BAUD_MAX)
                         ? c.uart_baud : UART_BAUD_DEFAULT);

    /* 网络：只在参数看起来合理时才重配（避免把栈配死） */
    {
        uint8_t  ok = 1u;
        for (i = 0; i < 4u; i++)
        {
            if (c.ip[i] == 0u && i < 3u) { ok = 0u; }
        }
        if (c.net_port == 0u) { ok = 0u; }
        if (ok)
        {
            link_eth_reconfigure(c.ip, c.gw, c.mask, c.net_port);
        }
    }

    /* ★ 工作模式：持久化了就恢复它（否则掉电后板子回到性能模式，
     *   而上位机配置里写的是透传 —— 两边不一致且**没有任何提示**）。 */
    {uint8_t default_gamepad[GP_CONFIG_BYTES];gp_defaults(default_gamepad);dev_hid_gamepad_set(default_gamepad,GP_CONFIG_BYTES);}
    {const uint8_t *extension=(const uint8_t *)(CFG_FLASH_ADDR+64u);
     unsigned n=extension[3]==1?GP_BASE_BYTES:extension[3]==2?GP_LEGACY_CONFIG_BYTES:extension[3]==3?GP_RESPONSE_CONFIG_BYTES:extension[3]==4?GP_INPUT_CONFIG_BYTES:extension[3]==5?GP_UNIFORM_DELAY_CONFIG_BYTES:extension[3]==6?GP_DELAY_CONFIG_BYTES:GP_CONFIG_BYTES;
     if(s_valid && extension[0]=='J' && extension[1]=='G' && extension[2]=='P' && (extension[3]>=1 && extension[3]<=7) &&
        proto_crc16(extension,4+n)==proto_get_u16(extension+4+n))
        dev_hid_gamepad_set(extension+4,(uint16_t)n);}
    dev_hid_set_mode(c.mode<=MODE_GAMEPAD?c.mode:MODE_PERF);
    link_log("cfg identity=%s mode=%u saved=%u",
             g_cfg.ident_mode==IDENT_CLONE?"clone":"local",(unsigned)dev_hid_get_mode(),(unsigned)s_valid);

    /* ★★ 身份与配置必须一致：配置说"本地身份"，那就必须**真的把克隆清掉**。
     *   这是 CMD_SET_IDENTITY 那条路径同类问题的第二处：
     *   "恢复默认设置"（CMD_RESET_CONFIG）与上电时都会走到这里，
     *   只改 g_cfg.ident_mode 而不清克隆的话，板子仍然顶着真设备的身份，
     *   而上位机与配置里写的都是"本地身份" —— 两边不一致且没有任何提示。 */
    if (g_cfg.ident_mode != IDENT_CLONE)
    {
        dev_hid_clear_clone();
    }

    dev_hid_set_rate(g_cfg.rate);
}

void cfg_store_save(void)
{
    cfg_blob_t c;
    uint8_t gamepad_extension[4+GP_CONFIG_BYTES+2];
    cfg_blob_t rb;                  /* 回读校验用 */
    FLASH_Status st;

    cfg_set_defaults(&c);
    /* 用当前运行值覆盖默认值 */
    c.pass_mode         = g_cfg.pass_mode;
    c.rate              = g_cfg.rate;
    c.smooth_on         = g_cfg.smooth_on;
    c.smooth_steps      = g_cfg.smooth_steps;
    c.smooth_maxstep    = g_cfg.smooth_maxstep;
    c.ident_mode        = g_cfg.ident_mode;
    c.mode              = (uint8_t)dev_hid_get_mode();   /* ★ 工作模式也要存 */
    c.inject_timeout_ms = g_cfg.inject_timeout_ms;
    c.kbd_hold_guard_ms = g_cfg.kbd_hold_guard_ms;
    c.uart_baud         = link_serial_get_baud();
    /* Keep the 42-byte Flash layout, without passing an unaligned packed
     * member as an ordinary uint16_t pointer to another function. */
    {uint16_t port;link_eth_get_config(c.ip,c.gw,c.mask,&port);c.net_port=port;}

    c.crc = proto_crc16((const uint8_t *)&c, (uint32_t)c.size);

    gamepad_extension[0]='J';gamepad_extension[1]='G';gamepad_extension[2]='P';gamepad_extension[3]=7;
    dev_hid_gamepad_get(gamepad_extension+4);
    proto_put_u16(gamepad_extension+4+GP_CONFIG_BYTES,proto_crc16(gamepad_extension,4+GP_CONFIG_BYTES));
    FLASH_Unlock();
    st = FLASH_ErasePage(CFG_FLASH_ADDR);
    if (st == FLASH_COMPLETE)
    {
        flash_write_words(CFG_FLASH_ADDR, (const uint8_t *)&c, (uint16_t)sizeof(c));
        flash_write_words(CFG_FLASH_ADDR+64u,gamepad_extension,sizeof(gamepad_extension));

        /* ★★ 回读校验（2026-10-15 二轮审计补）。
         *   原来"擦除成功"就直接认定保存成功 —— 但"写进去了吗"根本没查过。
         *   而配置页地址依赖芯片实际 Flash 容量（本项目按 992KB 取最后一页），
         *   万一地址落在容量之外，擦写可能"返回成功但什么都没变"，
         *   于是下次上电读到旧数据/默认值，用户以为存上了。
         *   现在：回读 + 比 CRC，只有真的读得回来才算保存成功。 */
        memcpy(&rb, (const void *)CFG_FLASH_ADDR, sizeof(rb));
        if (memcmp((const void *)(CFG_FLASH_ADDR+64u),gamepad_extension,sizeof(gamepad_extension))==0 && cfg_checksum_ok(&rb) &&
            rb.size == c.size &&
            proto_crc16((const uint8_t *)&rb, (uint32_t)rb.size) == c.crc)
        {
            s_valid = 1u;
            link_log("cfg: saved(verified)");
        }
        else
        {
            /* 存不进去不是"小事"：用户会以为参数保住了。
             * 置故障让灯语/上位机都能看到，并保持"配置无效"（下电后回默认值）。 */
            s_valid = 0u;
            safety_set_fault(0xE4u);
            link_log("cfg: 回读校验失败（地址 0x%08X 可能超出本芯片 Flash）",
                     (unsigned)CFG_FLASH_ADDR);
        }
    }
    else
    {
        safety_set_fault(0xE5u);
        link_log("cfg: erase fail %d", (int)st);
    }
    FLASH_Lock();
}

void cfg_store_reset(void)
{
    FLASH_Unlock();
    (void)FLASH_ErasePage(CFG_FLASH_ADDR);
    FLASH_Lock();
    s_valid = 0u;
    link_log("cfg: reset");
}
