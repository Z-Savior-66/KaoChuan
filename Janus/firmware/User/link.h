/**
 * @file    link.h
 * @brief   链路抽象层 —— 串口 / 网口 对上层完全等价
 *
 * 架构依据：Apotheosis 把"设备怎么连"视为部署决策而非架构决策，
 * 串口参数与网络参数在 open() 里是并列的。因此固件侧也要做到
 * **同一套帧格式 + 同一套分发逻辑，链路只是搬运工**。
 *
 * 上层（dispatch）只认 proto_frame_t，不关心它从哪条链路来。
 */

#ifndef __LINK_H__
#define __LINK_H__

#include "app_cfg.h"
#include "proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_MAX                3u      /* UART2 / UART3 / ETH */

/* ============================ 链路对象 ============================ */

typedef struct link_s
{
    uint8_t     id;                         /* LINK_*                          */
    uint8_t     up;                         /* 链路是否可用                     */
    uint8_t     enabled;                    /* 是否被配置启用                   */
    const char *name;                       /* 便于日志                        */

    proto_rx_t  rx;                         /* 帧解析器（每链路独立，互不串扰）  */
    uint32_t    rx_bytes;
    uint32_t    tx_bytes;
    uint32_t    tx_drop;
    uint32_t    last_rx_ms;                 /* 最近收到字节的时刻（断连保护用）  */
    uint32_t    last_frame_ms;              /* 最近收到 CRC 正确协议帧的时刻     */

    /* 链路各自的发送实现；返回 0 失败、1 成功 */
    int       (*send)(struct link_s *l, const uint8_t *data, uint16_t len);

    /* 主循环独占解析/分发；串口从 DMA 消费，网口从数据报队列消费 */
    void      (*poll)(struct link_s *l);

    /* 链路私有数据指针 */
    void       *priv;
} link_t;

/* ============================ 全局 ============================ */

extern link_t g_link[LINK_MAX];

/* 中断、轮询、日志与状态查询必须共享同一份对象，不能复制 link_t 快照。 */
#define g_link_uart2 (g_link[0])
#define g_link_uart3 (g_link[1])
#define g_link_eth   (g_link[2])

/**
 * @brief 取出某个链路 ID 的对象
 * @return 指针；未启用返回 NULL
 */
link_t *link_get(uint8_t id);

void link_init_all(void);

/** 轮询所有链路，把新数据喂进各自的解析器 */
void link_poll_all(void);
/** Bounded serial work at main-loop/USB-host checkpoints; never called from ISR. */
void link_poll_fast(void);

/**
 * @brief 向指定链路发送一帧
 * @param  ack_req 请求应答
 * @return 1 = 已入队；0 = 该链路不可用或缓冲满
 * @note   非阻塞。串口走 TX 环形缓冲 + 分段 DMA；网口入队后由主循环交给 WCHNET。
 */
uint8_t link_send_frame(link_t *l, uint8_t cmd, uint8_t seq, uint8_t ack_req,
                        const uint8_t *payload, uint8_t payload_len);

/**
 * @brief 向【所有可用链路】广播一帧（异步上报用）
 * @note  上位机可能同时连着串口和网口，异步事件必须两边都发。
 */
void link_broadcast(uint8_t cmd, uint8_t seq, const uint8_t *payload, uint8_t payload_len);

/** 最近有数据到来的链路 ID（LINK_NONE 表示全都静默） */
uint8_t link_active_id(void);

/** 所有链路的静默时长（ms），取最近一条 */
uint32_t link_idle_ms(void);

/** 链路状态字符串，用于日志 */
const char *link_state_name(uint8_t id);

/* ============================ 串口 ============================ */

/** 初始化两条串口链路（USART2 = 控制，USART3 = 副链路） */
void link_serial_init(void);
/** 改波特率（两路必须同值，见 app_cfg.h 的 CH346 约束说明） */
void link_serial_set_baud(uint32_t baud);
/** TX queue, DMA and physical UART shift register are empty; non-UART = ready. */
uint8_t link_serial_tx_idle(uint8_t link_id);
uint32_t link_serial_get_baud(void);
/** 串口日志输出（走 UART_AUX，行首带 '#' 与二进制帧区分） */
void link_log(const char *fmt, ...);

/* ============================ 网口 ============================ */

/** 初始化以太网 UDP 链路 */
void link_eth_init(void);
/** 重新配置网络参数（CMD_SET_NET） */
void link_eth_reconfigure(const uint8_t ip[4], const uint8_t gw[4],
                          const uint8_t mask[4], uint16_t port);
void link_eth_get_config(uint8_t ip[4], uint8_t gw[4], uint8_t mask[4], uint16_t *port);
uint8_t link_eth_is_linked(void);

#ifdef __cplusplus
}
#endif
#endif /* __LINK_H__ */
