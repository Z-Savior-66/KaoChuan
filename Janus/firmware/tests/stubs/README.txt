主机侧语法检查/单元测试用的替身与桩。

stubs/      —— 给 check_syntax.sh 用（配合官方真实头文件）
stubs-lite/ —— 给 run.sh 的单元测试用（自包含，不需要官方包）

stubs/
  core_riscv.h         RISC-V GCC 专有内联汇编（"+A" 约束）的替身，
                       Apple clang 解析不了真头；只提供编译期所需的
                       限定符与 NVIC 声明。
  system_ch32v4x7.h    官方原文件（extern 声明）。
  usb/                 USB 栈的桩（真文件是 vendor 的，按 docs/06 打补丁后拷入）。
  eth_driver.h         以太网栈的桩。

注意：**不要**在这里放 ch32v4x7.h / debug.h / core 外设头的替身。
那些必须用官方真实文件（签名才准确）；用空桩遮蔽真头会制造假错误。
唯一需要替身的是 core_riscv.h，原因是工具链差异而非接口差异。
