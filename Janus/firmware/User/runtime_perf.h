#ifndef JANUS_RUNTIME_PERF_H
#define JANUS_RUNTIME_PERF_H
#include <stdint.h>
#define RUNTIME_PERF_WORDS 13u
/* schema, clock_hz, idle_samples, idle_max_cycles, overruns, lost_bytes,
 * tx_chunks, tx_bytes, fast_requests, fast_commits, fast_max_cycles,
 * poll_samples, poll_max_gap_cycles. Counters wrap modulo 2^32. */
/* CH32V407 does not implement mcycle: reading it traps before UART polling.
 * TIM6 supplies a 1 MHz timebase, scaled into clock_hz units for API 3/4.
 * It is independent of the SysTick counter that vendor USB delays reset. */
uint32_t runtime_perf_now(void);
uint32_t runtime_perf_now_us(void);
uint32_t runtime_perf_clock_hz(void);
void runtime_perf_init(uint32_t clock_hz);
void runtime_perf_idle(uint32_t cycles);
void runtime_perf_rx_loss(uint32_t bytes);
void runtime_perf_tx(uint32_t bytes);
void runtime_perf_fast(uint32_t cycles,uint8_t committed);
void runtime_perf_poll(uint32_t now);
void runtime_perf_snapshot(uint32_t out[RUNTIME_PERF_WORDS]);
#endif
