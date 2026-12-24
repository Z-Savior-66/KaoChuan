/**
 * @file    proto.c
 * @brief   线协议帧解析 / 组帧实现（纯逻辑，无硬件依赖，可离线单元测试）
 *
 * 解析器特性：
 *   · 流式状态机，逐字节推进，O(1) 空间，无动态内存
 *   · 同步靠双字节魔数 0xA5 0x5C，前面有多余字节（例如日志文本）也能自动对齐
 *   · CRC 校验失败不丢弃后续数据，只从当前帧之后继续找魔数
 *   · 缓冲满时丢弃最旧一半并计数，保证不会死锁
 */

#include "proto.h"

/* ============================ CRC-16/MODBUS ============================ */

/**
 * @brief  CRC-16/MODBUS：初值 0xFFFF，多项式 0x8005 反射（0xA001）
 * @note   与常用实现等价：crc ^= byte; 8 次 (crc&1 ? (crc>>1)^0xA001 : crc>>1)
 */
uint16_t proto_crc16(const uint8_t *data, uint32_t len)
{
    uint16_t crc = 0xFFFFu;
    uint32_t i;
    static const uint16_t nibble[16]={
        0x0000u,0xCC01u,0xD801u,0x1400u,0xF001u,0x3C00u,0x2800u,0xE401u,
        0xA001u,0x6C00u,0x7800u,0xB401u,0x5000u,0x9C01u,0x8801u,0x4400u};

    for (i = 0; i < len; i++)
    {
        crc ^= (uint16_t)data[i];
        crc=(uint16_t)((crc>>4)^nibble[crc&15u]);
        crc=(uint16_t)((crc>>4)^nibble[crc&15u]);
    }
    return crc;
}

/* ============================ 组帧 ============================ */

uint16_t proto_build(uint8_t *out, uint8_t cmd, uint8_t seq, uint8_t ack_req,
                     const uint8_t *payload, uint8_t payload_len)
{
    uint16_t crc;
    uint8_t  i;

    if (payload_len > PROTO_MAX_PAYLOAD)
    {
        return 0u;
    }

    out[0] = PROTO_MAGIC0;
    out[1] = PROTO_MAGIC1;
    out[2] = payload_len;
    out[3] = (uint8_t)((seq & PROTO_SEQ_MASK) | (ack_req ? PROTO_SEQ_ACK_REQ : 0u));
    out[4] = cmd;

    for (i = 0; i < payload_len; i++)
    {
        out[5u + i] = payload[i];
    }

    /* CRC 覆盖 LEN..PAYLOAD，即从下标 2 起共 payload_len + 3 字节 */
    crc = proto_crc16(&out[2], (uint32_t)payload_len + 3u);
    out[5u + payload_len]      = (uint8_t)(crc & 0xFFu);
    out[5u + payload_len + 1u] = (uint8_t)(crc >> 8);

    return (uint16_t)(payload_len + PROTO_OVERHEAD);
}

/* ============================ 解析器 ============================ */

/** 丢弃缓冲区最旧的 n 字节，保留尾部 */
static void rx_drop_head(proto_rx_t *rx, uint16_t n)
{
    uint16_t i;

    if (n >= rx->len)
    {
        rx->len = 0u;
        return;
    }
    for (i = 0; i < (uint16_t)(rx->len - n); i++)
    {
        rx->buf[i] = rx->buf[n + i];
    }
    rx->len = (uint16_t)(rx->len - n);
}

/**
 * @brief 从缓冲区开头尝试解析出一帧
 * @return 1 = 成功（out 填好，且已把该帧从缓冲区移除）
 *         0 = 数据不足，等更多字节
 *        -1 = 该位置不是有效帧（已移除 1 字节后重试）
 */
static int8_t rx_try_parse(proto_rx_t *rx, proto_frame_t *out)
{
    uint8_t  plen;
    uint16_t total;
    uint16_t crc_calc;
    uint16_t crc_wire;

    /* 至少要有帧头 */
    if (rx->len < PROTO_HDR_LEN)
    {
        return 0;
    }

    /* 找魔数；不是魔数就从缓冲区头部丢掉 1 字节（日志文本等噪声自动跳过） */
    if (rx->buf[0] != PROTO_MAGIC0 || rx->buf[1] != PROTO_MAGIC1)
    {
        return -1;
    }

    plen = rx->buf[2];
    if (plen > PROTO_MAX_PAYLOAD)
    {
        /* 长度非法：丢掉这个魔数，重新同步 */
        return -1;
    }

    total = (uint16_t)plen + PROTO_OVERHEAD;
    if (rx->len < total)
    {
        return 0;                       /* 还没收全 */
    }

    crc_calc = proto_crc16(&rx->buf[2], (uint32_t)plen + 3u);
    crc_wire = (uint16_t)(rx->buf[5u + plen] | ((uint16_t)rx->buf[6u + plen] << 8));

    if (crc_calc != crc_wire)
    {
        rx->crc_err++;
        return -1;                      /* CRC 错：丢 1 字节，继续找下一帧 */
    }

    out->seq = rx->buf[3];
    out->cmd = rx->buf[4];
    out->len = plen;
    {
        uint8_t i;
        for (i = 0; i < plen; i++)
        {
            out->payload[i] = rx->buf[5u + i];
        }
    }

    rx_drop_head(rx, total);
    rx->ok_frames++;
    return 1;
}

uint8_t proto_rx_pop(proto_rx_t *rx, proto_frame_t *out)
{
    int8_t r;

    for (;;)
    {
        r = rx_try_parse(rx, out);
        if (r == 1)  { return 1u; }
        if (r == -1) { rx_drop_head(rx, 1u); continue; }   /* 跳过 1 字节重新同步 */
        return 0u;                                          /* 数据不足 */
    }
}

uint16_t proto_rx_free(const proto_rx_t *rx)
{
    if (rx == NULL) { return 0u; }
    if (rx->len >= sizeof(rx->buf)) { return 0u; }
    return (uint16_t)(sizeof(rx->buf) - rx->len);
}

uint8_t proto_rx_feed(proto_rx_t *rx, const uint8_t *data, uint16_t n, proto_frame_t *out)
{
    uint16_t i;

    /* 大块输入不能在清空缓冲后仍照抄 n 字节；旧代码会越界写入。
     * dispatch_feed 逐字节推进，因此正常链路不会走这条有损兜底。 */
    if (n > sizeof(rx->buf))
    {
        data += n - sizeof(rx->buf);
        n = (uint16_t)sizeof(rx->buf);
        rx->len = 0u;
        rx->crc_err++;
    }

    /* 空间不足：先腾出一半，牺牲最旧的数据而不是卡死 */
    if ((uint32_t)rx->len + n > sizeof(rx->buf))
    {
        rx->crc_err++;                  /* 计入"丢弃"，便于上位机观察 */
        rx_drop_head(rx, (uint16_t)(sizeof(rx->buf) / 2u));
        if ((uint32_t)rx->len + n > sizeof(rx->buf))
        {
            rx->len = 0u;               /* 还是不够：整段丢弃（极端情况） */
        }
    }

    for (i = 0; i < n; i++)
    {
        rx->buf[rx->len++] = data[i];
    }

    /* 一次喂入最多产出 1 帧（避免长循环影响实时性）；
     * 调用方用 proto_rx_pop() 继续榨出剩余帧。 */
    return proto_rx_pop(rx, out);
}
