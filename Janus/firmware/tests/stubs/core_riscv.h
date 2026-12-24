/*
 * core_riscv.h —— 主机侧语法/单元测试用的**替身**（stub）
 *
 * 官方 SRC/Core/core_riscv.h 里有大量 RISC-V GCC 专有内联汇编，例如
 *     __asm volatile ("csrr %0, 0x7c0" : "=r"(x));
 *     __asm volatile ("amoadd.w.aqrl %1, %2, (%0)" : "+A"(mem) ...);
 * clang 会直接报 "invalid output constraint '+A' in asm"，
 * 导致任何包含 ch32v4x7.h 的文件都无法做语法检查。
 *
 * 主机侧检查的目的不是执行 RISC-V 代码，只是要发现：漏 include、
 * 拼错的名字、类型不匹配。所以这里只提供**编译期需要的类型与声明**。
 *
 * ★ 只替身这一个文件。其余头（ch32v4x7.h / ch32v4x7_conf.h / 全部外设头 /
 *   debug.h）都必须用官方真实文件 —— 签名才准确，检查才有意义。
 *   用空桩遮蔽真头只会制造假错误（本项目曾因此误判过一轮）。
 *
 * 编译时把本目录放在 -I 列表的官方 Core 目录**之前**即可遮蔽。
 */
#ifndef __CORE_RISCV_H__
#define __CORE_RISCV_H__

#include <stdint.h>
#include <stddef.h>

/* ---- 寄存器限定符 ---- */
#define __I       volatile const
#define __O       volatile
#define __IO      volatile
#define __IM      volatile const
#define __OM      volatile
#define __IOM     volatile

#define RV_STATIC_INLINE  static inline

/* ---- 官方定义的整型别名（外设头大量使用 u8/u16/u32） ---- */
typedef const uint64_t uc64;
typedef const uint32_t uc32;
typedef const uint16_t uc16;
typedef const uint8_t  uc8;

typedef __I uint64_t vuc64;
typedef __I uint32_t vuc32;
typedef __I uint16_t vuc16;
typedef __I uint8_t  vuc8;

typedef const int64_t sc64;
typedef const int32_t sc32;
typedef const int16_t sc16;
typedef const int8_t  sc8;

typedef __I int64_t vsc64;
typedef __I int32_t vsc32;
typedef __I int16_t vsc16;
typedef __I int8_t  vsc8;

typedef uint64_t  u64;
typedef uint32_t  u32;
typedef uint16_t  u16;
typedef uint8_t   u8;

typedef __IO uint64_t vu64;
typedef __IO uint32_t vu32;
typedef __IO uint16_t vu16;
typedef __IO uint8_t  vu8;

typedef int64_t  s64;
typedef int32_t  s32;
typedef int16_t  s16;
typedef int8_t   s8;

typedef __IO int64_t vs64;
typedef __IO int32_t vs32;
typedef __IO int16_t vs16;
typedef __IO int8_t  vs8;

/* ---- 官方定义的枚举（外设库签名依赖） ---- */
typedef enum { NoREADY = 0, READY = !NoREADY } ErrorStatus;
typedef enum { DISABLE  = 0, ENABLE = !DISABLE } FunctionalState;
typedef enum { RESET    = 0, SET    = !RESET   } FlagStatus, ITStatus;

/* ---- NVIC / 内核控制：只声明（真实现是内联汇编，主机侧不链接） ---- */
void NVIC_SetPriority(int32_t IRQn, uint32_t priority);
void NVIC_EnableIRQ(int32_t IRQn);
void NVIC_DisableIRQ(int32_t IRQn);
void NVIC_SystemReset(void);

#define __WFI()      do {} while (0)
#define __NOP()      do {} while (0)
#define __EBREAK()   do {} while (0)

/* 内核时钟（官方由 system_ch32v4x7.c 定义） */
extern uint32_t SystemCoreClock;
extern uint32_t SystemClock;
extern uint32_t HCLKClock;

#endif /* __CORE_RISCV_H__ */
