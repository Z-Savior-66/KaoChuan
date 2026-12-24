/**
 * @file    dispatch.h
 * @brief   命令分发：帧 → 行为
 *
 * 本模块是"协议"与"架构"的接缝处：
 *   每一条命令都直接对应 Apotheosis 的一个 IDriver 方法或一个架构契约，
 *   映射表见 docs/01-架构与Apotheosis对齐.md 第 2 节。
 *
 * 关键约束：
 *   · 处理路径上不做任何阻塞动作（不等待、不重传）
 *   · 应答默认不发；只有 SEQ 的 ACK_REQ 位置 1 时才回 ACK/NAK
 *   · 任何命令都必须"到达即生效"，不排队延后
 */

#ifndef __DISPATCH_H__
#define __DISPATCH_H__

#include "app_cfg.h"
#include "proto.h"
#include "link.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  把某条链路新收到的原始字节喂进来：解析 → 分发
 * @note   只由主循环中的串口 DMA 消费者和网口收包路径调用。
 *         解析出多少帧就处理多少帧（一次喂入通常只有 1 帧）。
 */
/**
 * @brief 把一段字节喂给解析器并处理其中的帧
 * @param data 数据；**NULL/len==0 表示"只榨缓冲里已解出的帧"**
 * @return **实际消费掉的字节数**（0..len）
 *
 * ★★ 调用方必须检查返回值：单次调用最多处理 8 帧（限制中断工作量），
 *    没处理完的字节**不被消费**，要由调用方下一轮继续喂。
 *    一次喂入过大时（解析缓冲只有约 106 字节），不这么做就会**静默丢掉最前面的命令**。
 */
uint16_t dispatch_feed(link_t *l, const uint8_t *data, uint16_t len);

/** 单片最大喂入字节数（必须小于解析缓冲） */
#define DISPATCH_FEED_SLICE     64u

/** 初始化分发器（清统计） */
void dispatch_init(void);
void dispatch_set_inject_timeout(uint16_t ms);

/** 周期任务（1ms）：断连保护判定 */
void dispatch_tick_1ms(void);

/** 注入是否处于"允许"状态（断连保护未触发） */
uint8_t dispatch_inject_allowed(void);

/** 填充统计快照（CMD_GET_STATS） */
void dispatch_fill_stats(proto_stats_t *st);

/** 主动推送异步事件（链路状态、USB 枚举等） */
void dispatch_async_event(uint8_t evt, uint8_t arg);

/** 主动推送真实按键状态（订阅后由 state 变化触发） */
void dispatch_async_buttons(void);

/** 主动推送真实键盘状态 */
void dispatch_async_keys(void);

/* ============================================================================
 * ★★ 中断安全边界（2026-10-15 审计后新增）
 * ============================================================================
 * 命令的执行路径是：UART IDLE 中断 → dispatch_feed() → handle_frame()。
 * 也就是说**命令是在中断里执行的**，那么任何"重活"都会被放大成两类事故：
 *
 *   1. 8K 上报节拍（TIM5）在中断里，而工程没有中断嵌套 ⇒ 重活期间节拍**直接停摆**；
 *   2. WCHNET 协议栈（libwchnet.a）不是可重入的，中断里调它可能与主循环
 *      的 WCHNET_MainTask/SocketRecv 互相破坏。
 *
 * 所以那些"重活"和"协议栈调用"一律改成：中断里只**置标志**，
 * 由主循环调 dispatch_task() 真正执行。
 * ========================================================================== */

/** 请求"下一个主循环迭代里"推送真实按键状态（可在中断里调用） */
void dispatch_request_async_buttons(void);

/** 请求"下一个主循环迭代里"推送真实键盘状态（可在中断里调用） */
void dispatch_request_async_keys(void);

/** 请求"下一个主循环迭代里"推送一个异步事件（可在中断里调用，最多缓存 4 条） */
void dispatch_request_async_event(uint8_t evt, uint8_t arg);

/** 因队列满而被丢弃的异步事件数（诊断；队列深度见 dispatch.c 的 ASYNC_Q_MAX） */
uint16_t dispatch_async_drop_events(void);

/**
 * @brief 主循环任务：执行被推迟的重活与异步上报
 * @note  只允许在主循环里调用（绝不要在中断里调）。
 *        附带好处：**日志/格式化也在这里做** —— link_log 内部是 vsnprintf，
 *        十几微秒的开销放在中断里会直接吃掉 8K 节拍的一个预算。
 */
/**
 * @brief 把解析缓冲里剩余的帧榨干（主循环每轮调用）
 * ★ 单次 feed 最多处理 8 帧，多出来的会留在缓冲里；只有新字节到达时才会再处理。
 *   不主动榨的话，一次下发很多命令时第 9 条之后会**卡住**（见 dispatch.c 的说明）。
 */
void dispatch_drain_inputs(void);

void dispatch_task(void);

#ifdef __cplusplus
}
#endif
#endif /* __DISPATCH_H__ */
