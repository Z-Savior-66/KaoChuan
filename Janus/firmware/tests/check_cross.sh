#!/bin/sh
# ============================================================================
# ★ RISC-V 交叉编译检查 —— 最强的验证
#
# 用真实的 riscv64-elf-gcc 把固件编成 **elf32-littleriscv 目标文件**，
# 使用**官方真实的头文件**（外设库 / core_riscv.h / USB 栈 / WCHNET）。
#
# 与 check_syntax.sh 的区别：
#   · 语法检查用 clang（主机 ISA），core_riscv.h 要替身（clang 不认 RISC-V 内联汇编）
#   · 本检查用真 RISC-V GCC，core_riscv.h 用**官方原件**
#   → 能验证到目标架构上的真实可编译性
#
# 前提：装了 riscv64-elf-gcc（brew install riscv64-elf-gcc）
#       —— 不带 newlib，所以用 tests/rv-stubs 里的 freestanding 最小头。
#       真实构建用 MounRiver 自带的 WCH 版 GCC（带 newlib）。
#
# 用法:  EVT=/path/to/EVT/EXAM sh tests/check_cross.sh
# ============================================================================
cd "$(dirname "$0")/.." || exit 1

EVT=${EVT:-/tmp/sch002/官方例程/EVT/EXAM}
RV=${RV:-riscv64-elf-gcc}

command -v "$RV" >/dev/null 2>&1 || {
    echo "未找到 $RV —— 跳过交叉编译检查（brew install riscv64-elf-gcc）"
    exit 0
}
[ -d "$EVT/USBHS" ] || { echo "找不到官方 EVT 目录，请设置 EVT" >&2; exit 1; }

sh tests/prepare_vendor.sh >/dev/null || exit 1
OUT=$(mktemp -d)

INC="-IUser -Itests/rv-stubs -Itests/vendor -I$EVT/SRC/Peripheral/inc -I$EVT/SRC/Core -I$EVT/SRC/Debug -I$EVT/ETH/NetLib"
# -march 必须带 zicsr **和 zifencei**：
#   core_riscv.h 用到 CSR 指令（zicsr）与 fence.i（zifencei）。
#   只写 rv32imac_zicsr 会在汇编阶段报
#       "unrecognized opcode `fence.i', extension `zifencei' required"
#   —— 这是工具链的 -march 选型问题，不是代码问题。
# 注意 -Wno-attributes：mainline GCC 不认识 WCH 私有的
#   __attribute__((interrupt("WCH-Interrupt-fast")))，会告警（见 docs/03）。
#   MounRiver 自带的 WCH 版 GCC 完全支持。
CFLAGS="-Os -ffreestanding -std=gnu11 -march=rv32imac_zicsr_zifencei -mabi=ilp32 -Wno-attributes -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable -Wno-unused-const-variable"

OK=0; BAD=0
echo "=== 1/2  本工程源码 → elf32-littleriscv ==="
for f in User/*.c; do
    printf "  %-24s " "$(basename "$f")"
    if $RV -c $CFLAGS $INC "$f" -o "$OUT/$(basename "${f%.c}").o" >/tmp/_rv.err 2>&1; then
        echo "OK"; OK=$((OK+1))
    else
        echo "FAIL"; BAD=$((BAD+1))
        head -6 /tmp/_rv.err | sed 's/^/      /'
    fi
done
echo "  -> $OK OK / $BAD FAIL"

VOK=0; VBAD=0
echo
echo "=== 2/2  打过 docs/06 补丁的 vendor USB 栈 ==="
for f in tests/vendor/usb/*.c; do
    printf "  %-24s " "$(basename "$f")"
    if $RV -c $CFLAGS $INC "$f" -o "$OUT/v_$(basename "${f%.c}").o" >/tmp/_rv.err 2>&1; then
        echo "OK"; VOK=$((VOK+1))
    else
        echo "FAIL"; VBAD=$((VBAD+1))
        head -6 /tmp/_rv.err | sed 's/^/      /'
    fi
done
echo "  -> $VOK OK / $VBAD FAIL"

echo
echo "生成的目标文件架构："
$RV -print-multiarch 2>/dev/null | head -1
/opt/homebrew/bin/riscv64-elf-objdump -f "$OUT/main.o" 2>/dev/null | sed -n 2p | sed 's/^/  /'

rm -rf "$OUT"

if [ $((BAD + VBAD)) -eq 0 ]; then
    echo
    echo "RISC-V 交叉编译全部通过"
    exit 0
fi
echo
echo "RISC-V 交叉编译有失败"
exit 1
