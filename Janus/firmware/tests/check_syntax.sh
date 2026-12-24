#!/bin/sh
# ============================================================================
# 全量语法检查（不需要 RISC-V 工具链）
#
# 做法：用**官方真实的头文件**（外设库 / debug / WCHNET / USB 栈）配上
#       一个 core_riscv.h 替身（RISC-V GCC 专有内联汇编 clang 解析不了），
#       对全部源文件做 -fsyntax-only。
#
# 能发现：漏 include（隐式函数声明）、拼错的名字、类型不匹配、
#         不完整类型上的 sizeof、vendor 栈与工程之间的接口缺定义。
#
# 用法:  EVT=/path/to/EVT/EXAM sh tests/check_syntax.sh
# ============================================================================
cd "$(dirname "$0")/.." || exit 1

EVT=${EVT:-/tmp/sch002/官方例程/EVT/EXAM}
CC=${CC:-cc}

if [ ! -d "$EVT/USBHS" ]; then
    echo "找不到官方 EVT 目录。请设置 EVT 指向 .../EVT/EXAM" >&2
    exit 1
fi

sh tests/prepare_vendor.sh >/dev/null || exit 1

INC="-IUser -Itests/stubs -Itests/vendor -I$EVT/SRC/Peripheral/inc -I$EVT/SRC/Debug -I$EVT/ETH/NetLib"
WARN="-Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable -Wno-unused-const-variable"

OK=0; BAD=0
echo "=== 1/2  本工程源码 ==="
for f in User/*.c; do
    printf "  %-24s " "$(basename "$f")"
    if $CC -std=gnu11 -fsyntax-only $WARN $INC "$f" >/tmp/_syn.err 2>&1; then
        echo "OK"; OK=$((OK+1))
    else
        echo "FAIL"; BAD=$((BAD+1))
        grep "error:" /tmp/_syn.err | head -4 | sed 's/^/      /'
    fi
done
echo "  -> $OK OK / $BAD FAIL"

VOK=0; VBAD=0
echo
echo "=== 2/2  打过 docs/06 补丁的 vendor USB 栈 ==="
for f in tests/vendor/usb/*.c; do
    printf "  %-24s " "$(basename "$f")"
    if $CC -std=gnu11 -fsyntax-only $WARN $INC "$f" >/tmp/_syn.err 2>&1; then
        echo "OK"; VOK=$((VOK+1))
    else
        echo "FAIL"; VBAD=$((VBAD+1))
        grep "error:" /tmp/_syn.err | head -4 | sed 's/^/      /'
    fi
done
echo "  -> $VOK OK / $VBAD FAIL"

echo
if [ $((BAD + VBAD)) -eq 0 ]; then
    echo "语法检查全部通过"
    exit 0
fi
echo "语法检查有失败"
exit 1
