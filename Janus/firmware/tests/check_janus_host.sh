#!/bin/sh
# ============================================================================
# Janus 主机侧源码的语法检查
#
# 检查对象：Apotheosis/mouse/janus/*.cpp 与 Apotheosis/mouse/janus_driver.cpp
#
# 两个环境细节：
#   · -fno-char8_t
#     mouse_driver.h 用了 u8"..." 字面量。C++20 下 u8"" 是 char8_t[]，
#     返回 const char* 会报错。MSVC（Apotheosis 的实际工具链）关掉了 char8_t，
#     所以这里也要关掉才对得上 —— 否则会报一堆和本次改动无关的假错误。
#   · janus_transport.cpp 在非 Windows 上编译成"返回不支持"的桩，
#     所以它在本机也能编过（真实实现只在 _WIN32 下编译）。
#
# 用法: sh tests/check_janus_host.sh
# ============================================================================
cd "$(dirname "$0")/.." || exit 1

APO=../../Apotheosis/src
JANUS_DIR=../host/janus
CXX=${CXX:-c++}
WARN="-Wall -Wextra -Wno-unused-parameter"

if [ ! -f "$JANUS_DIR/janus_proto.cpp" ]; then
    echo "找不到 $JANUS_DIR"; exit 1
fi

OK=0; BAD=0
for f in "$JANUS_DIR/janus_proto.cpp" "$JANUS_DIR/janus_transport.cpp" \
         "$JANUS_DIR/janus_connection.cpp" "$APO/mouse/janus_driver.cpp"; do
    printf "  %-26s " "$(basename "$f")"
    if $CXX -std=c++20 -fno-char8_t -fsyntax-only $WARN \
            -I"$APO/mouse" -I"$APO" -I../host "$f" >/tmp/_jh.err 2>&1; then
        echo "OK"; OK=$((OK+1))
    else
        echo "FAIL"; BAD=$((BAD+1))
        grep "error:" /tmp/_jh.err | head -4 | sed 's/^/      /'
    fi
done
echo
echo "  -- 接线表达式（复刻 Apotheosis 的挂载处）--"
printf "  %-26s " "wiring_expr_test"
if $CXX -std=c++20 -fno-char8_t -Wall -Wextra -Wno-unused-parameter \
        -I"$APO/mouse" -I"$APO" -I../host -I"$JANUS_DIR" -pthread \
        tests/janus_wiring_expr_test.cpp \
        "$JANUS_DIR/janus_proto.cpp" "$JANUS_DIR/janus_transport.cpp" \
        "$JANUS_DIR/janus_connection.cpp" "$APO/mouse/janus_driver.cpp" \
        -o /tmp/_janus_wire >/tmp/_jw.err 2>&1; then
    if /tmp/_janus_wire >>/tmp/_jw.err 2>&1; then
        echo "OK"; tail -1 /tmp/_jw.err | sed 's/^/         /'; OK=$((OK+1))
    else
        echo "FAIL"; BAD=$((BAD+1)); tail -4 /tmp/_jw.err | sed 's/^/      /'
    fi
else
    echo "FAIL(build)"; BAD=$((BAD+1))
    grep "error:" /tmp/_jw.err | head -5 | sed 's/^/      /'
fi
echo "  -> $OK OK / $BAD FAIL"

# ---- 接口完整性测试：证明 JanusDriver 完整实现了 IDriver ----
printf "  %-26s " "driver_iface_test"
if $CXX -std=c++20 -fno-char8_t -Wall -Wextra -Wno-unused-parameter \
        -I"$APO/mouse" -I"$APO" -I../host -I"$JANUS_DIR" \
        tests/janus_driver_iface_test.cpp "$JANUS_DIR/janus_proto.cpp" \
        "$JANUS_DIR/janus_transport.cpp" "$JANUS_DIR/janus_connection.cpp" \
        "$APO/mouse/janus_driver.cpp" -pthread -o /tmp/_janus_iface >/tmp/_jh2.err 2>&1; then
    if /tmp/_janus_iface >>/tmp/_jh2.err 2>&1; then
        echo "OK"; tail -1 /tmp/_jh2.err | sed 's/^/         /'
    else
        echo "FAIL"; BAD=$((BAD+1)); tail -4 /tmp/_jh2.err | sed 's/^/      /'
    fi
else
    echo "FAIL(build)"; BAD=$((BAD+1))
    grep "error:" /tmp/_jh2.err | head -4 | sed 's/^/      /'
fi
echo "  -> $OK OK / $BAD FAIL"

[ "$BAD" = "0" ]
