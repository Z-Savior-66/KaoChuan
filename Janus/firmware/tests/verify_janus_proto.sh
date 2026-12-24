#!/bin/sh
# ============================================================================
# ★ Janus 协议交叉验证：固件(C) ↔ 主机(C++)
#
# 主机侧 (Apotheosis/mouse/janus/janus_proto.cpp) 和固件侧 (User/proto.c)
# 是**两套独立实现**。任何一处不一致（命令码、CRC 覆盖范围、小端、
# 结构体填充）都会导致"命令发出去没人懂"，而症状通常只是"设备没反应"。
#
# 本脚本把两边编到同一个可执行文件，逐条命令双向比对：
#     两边组出的字节**逐字节相同**
#     主机发的 → 固件能解析
#     固件发的 → 主机能解析
#     Stats 结构体逐字段偏移一致
#     能力位三方（主机↔固件↔Apotheosis）一致
#
# 用法:  sh tests/verify_janus_proto.sh
# ============================================================================
cd "$(dirname "$0")/.." || exit 1

JANUS_DIR=../host/janus
CC=${CC:-cc}
CXX=${CXX:-c++}
OUT=$(mktemp -d)

if [ ! -f "$JANUS_DIR/janus_proto.cpp" ]; then
    echo "找不到 $JANUS_DIR/janus_proto.cpp" >&2
    exit 1
fi

INC="-IUser -Itests/stubs-lite -I$JANUS_DIR"

# 固件侧是 C，主机侧是 C++ —— 分别用对应编译器，最后链接
$CC  -c -std=gnu11  -Os -IUser -Itests/stubs-lite User/proto.c -o "$OUT/fw.o" || exit 1
$CXX -c -std=c++20 -Os -Wall -Wextra $INC tests/verify_janus_proto.cpp -o "$OUT/test.o" || exit 1
$CXX -c -std=c++20 -Os -Wall -Wextra -I$JANUS_DIR "$JANUS_DIR/janus_proto.cpp" -o "$OUT/janus.o" || exit 1
$CXX "$OUT/test.o" "$OUT/janus.o" "$OUT/fw.o" -o "$OUT/verify" || exit 1

"$OUT/verify"
rc=$?
rm -rf "$OUT"
exit $rc
