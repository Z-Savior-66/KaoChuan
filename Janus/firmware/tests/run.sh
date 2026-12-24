#!/bin/sh
# KM002 固件 · 主机侧纯逻辑单元测试
#
# 只测不依赖寄存器的模块（proto / state / hid_report_map），
# 因此不需要 MounRiver 工具链，任何有 C 编译器的机器都能跑。
#
#   用法:  sh tests/run.sh
set -e
cd "$(dirname "$0")/.."

CC=${CC:-cc}
CXX=${CXX:-c++}
CFLAGS="-std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -IUser -Itests/stubs-lite"
FAIL=0

echo "=== 1/10  协议 + 状态机（R1/R2/R3 架构契约） ==="
$CC $CFLAGS tests/test_logic.c User/proto.c User/state.c -o /tmp/km002_logic
/tmp/km002_logic || FAIL=1

echo
echo "=== 2/10  HID 报表描述符解析 ==="
$CC $CFLAGS tests/test_hid_map.c User/hid_report_map.c -o /tmp/km002_hid
/tmp/km002_hid || FAIL=1

echo
echo "=== 3/10  dispatch / link（协议↔架构接缝） ==="
$CC $CFLAGS tests/test_dispatch.c tests/stubs-lite/test_link_stub.c \
    User/dispatch.c User/state.c User/proto.c User/link.c User/runtime_perf.c User/hid_diag.c User/gamepad.c -o /tmp/km002_dispatch
/tmp/km002_dispatch || FAIL=1

$CC $CFLAGS tests/test_hid_diag.c User/hid_diag.c User/state.c -o /tmp/km002_hid_diag
/tmp/km002_hid_diag || FAIL=1

echo
echo "--- 1b  ★ 状态灯语（现场唯一的"不看电脑"手段） ---"
#  灯语表在 README 里写着，但以前只做过语法检查 —— 于是"绿闪 = 正在注入"
#  从来没实现过也没人发现。这里用 GPIO 桩读回三路实际电平来钉住它。
$CC $CFLAGS tests/test_led.c User/led_rgb.c -o /tmp/km002_led
/tmp/km002_led || FAIL=1

echo
echo "--- 2b  ★ 设备描述符层（被控机看到的\"自我介绍\"） ---"
#  这个文件不碰寄存器，所以能像纯逻辑模块一样在主机上跑单元测试。
#  为什么必须测：它以前**只做过语法检查**，于是"序列号每次都越界写 24 字节"
#  活到了第二轮审计。这里跑两遍：
#    ① 普通编译：断言长度自洽 / 内容正确 / 描述符串得起来
#    ② sanitizer + -fno-sanitize-recover=all：越界/UB 直接让进程非 0 退出
#       （只加 -fsanitize 而不加 no-recover 时，UBSan 只打印、退出码仍是 0 ——
#         那等于没测；这一点是实测出来的）
$CC $CFLAGS tests/test_usb_desc.c User/usb_desc.c -o /tmp/km002_desc
/tmp/km002_desc || FAIL=1

if $CC -fsanitize=address,undefined -fno-sanitize-recover=all -x c /dev/null -o /dev/null >/dev/null 2>&1; then
    if $CC -std=c11 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
           -IUser -Itests/stubs-lite tests/test_usb_desc.c User/usb_desc.c \
           -o /tmp/km002_desc_san >/dev/null 2>&1; then
        /tmp/km002_desc_san || FAIL=1
    fi
fi

echo
echo "--- 3b  ★ 推送式回读的线上布局（必须与主机侧解码判据逐字节一致） ---"
$CC $CFLAGS tests/test_async_push.c \
    User/safety.c User/link.c User/proto.c User/state.c -o /tmp/km002_async
/tmp/km002_async || FAIL=1

echo
echo "=== 4/10  设备身份克隆 ==="
# ★ 连 hid_report_map.c 一起编：克隆要判"我们发得出符合这份描述符的报表吗"
$CC $CFLAGS tests/test_clone.c User/hid_clone.c User/hid_report_map.c -o /tmp/km002_clone
/tmp/km002_clone || FAIL=1

echo
# 静态分析需要 clang（Apple clang 自带 --analyze）。用的是 gcc 就跳过。
if $CC --analyze -x c /dev/null -o /dev/null >/dev/null 2>&1; then
    echo "=== 5/10  clang 静态分析（找单元测试覆盖不到的 UB） ==="
    SA=0
    for f in User/proto.c User/state.c User/hid_report_map.c User/hid_clone.c \
             User/dispatch.c User/link.c; do
        printf "  %-24s " "$(basename "$f")"
        if $CC --analyze -std=c11 -IUser -Itests/stubs-lite "$f" >/tmp/_sa.err 2>&1; then
            echo "OK"
        else
            echo "WARN"; SA=1
            grep "warning:" /tmp/_sa.err | head -3 | sed 's/^/      /'
        fi
    done
    [ "$SA" = "0" ] || FAIL=1
    echo
fi

echo "=== 6/10  全量语法检查（用官方真实头文件） ==="
sh tests/check_syntax.sh || FAIL=1

echo
echo "=== 7/10  ★ Janus 协议交叉验证（固件 C ↔ 主机 C++） ==="
sh tests/verify_janus_proto.sh || FAIL=1

echo
echo "=== 8/10  Janus 连接层（假传输，验证推送缓存与请求应答） ==="
JANUS_DIR=../host/janus
if [ -f "$JANUS_DIR/janus_connection.cpp" ]; then
    $CC -c -std=gnu11 -Os -IUser -Itests/stubs-lite User/proto.c -o /tmp/_fw_proto.o
    # ★ 连 janus_driver.cpp 一起编：t13 是**驱动层**用例（IDriver 的实现方），
    #   校验 physicalButtonPressed/physicalKeyPressed 的"未知 = -1"语义、
    #   修饰键，以及析构时对已下发屏蔽的解除。
    #   -fno-char8_t 是必须的：mouse_driver.h 里有 u8"..." 字面量，
    #   C++20 下 u8"" 是 char8_t[]，而 MSVC（真实工具链）关掉了 char8_t。
    $CXX -std=c++20 -fno-char8_t -Os -Wall -Wextra -pthread \
        -I"$JANUS_DIR" -I../Apotheosis/mouse -I../Apotheosis -IUser -Itests/stubs-lite \
        tests/janus_connection_test.cpp \
        "$JANUS_DIR/janus_connection.cpp" "$JANUS_DIR/janus_proto.cpp" \
        ../Apotheosis/mouse/janus_driver.cpp \
        /tmp/_fw_proto.o -o /tmp/km002_conn
    /tmp/km002_conn || FAIL=1
fi

echo
echo "=== 9/10  Janus 主机侧源码语法检查 + ★ 接线审计 ==="
sh tests/check_janus_host.sh || FAIL=1
echo
sh tests/check_wiring.sh || FAIL=1

echo
echo "=== 10/10  ★ RISC-V 交叉编译（真工具链 + 官方头文件） ==="
sh tests/check_cross.sh || FAIL=1

echo
if [ "$FAIL" = "0" ]; then
    echo "\033[32m全部测试通过\033[0m"
else
    echo "\033[31m有测试失败\033[0m"
fi
exit $FAIL
