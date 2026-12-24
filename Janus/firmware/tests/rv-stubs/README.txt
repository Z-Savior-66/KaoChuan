rv-stubs/ —— RISC-V 交叉编译检查用的最小 freestanding 头

用途：本机 brew 装的 riscv64-elf-gcc **不带 newlib**（没有 stdio.h/string.h）。
      为了能对目标 ISA 做**编译检查**，这里提供最小替代。

★ 真实构建不需要这些：MounRiver Studio Ⅱ 自带带 newlib 的 WCH 版 RISC-V GCC。
★ 这里只声明本工程用到的函数，不实现（只做 -c 编译，不链接）。

同理 system_ch32v4x7.h 是官方原文件（extern 声明），
而 core_riscv.h **不在这里** —— 交叉编译用的是官方真实的那个，
因为 RISC-V GCC 能正确解析它的内联汇编与 "+A" 约束（clang 不能）。
