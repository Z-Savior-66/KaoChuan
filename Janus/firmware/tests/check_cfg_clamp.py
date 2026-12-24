#!/usr/bin/env python3
"""
配置键的夹取口径一致性检查（运行期 ↔ 界面）

背景：`config.ini` 是**用户可以手改**的。运行期（`Apotheosis/config/config.cpp`）
加载时会把每个键夹到固件接受的范围；界面侧（`qt_ui/config/ConfigManager.cpp`）
负责把值送进/取出控件。

两处口径不一致时的表现是**静默不一致**：例如 `janus_mode = 2` 这种手改值，
`std::clamp(2, 0, 1)` 得 1（透传），而界面侧 `(v == 1) ? 1 : 0` 得 0（性能）——
于是"界面显示性能模式、运行期其实是透传模式"，没有任何提示。实测抓到过这个问题。

本脚本逐键比对两边的 (下界, 上界)，getter 与 setter 都要夹（只夹 getter 的话，
界面写进去的非法值仍然会落盘）。

用法：python3 tests/check_cfg_clamp.py <config.cpp> <ConfigManager.cpp>
退出码：0 = 一致；1 = 有不一致（打印明细）
"""
import re
import sys


def pairs(text, pattern):
    out = {}
    for m in re.finditer(pattern, text, re.S):
        out[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    return out


def main():
    if len(sys.argv) != 3:
        print("用法: check_cfg_clamp.py <config.cpp> <ConfigManager.cpp>")
        return 2

    with open(sys.argv[1], encoding="utf-8", errors="ignore") as f:
        cfg = f.read()
    with open(sys.argv[2], encoding="utf-8", errors="ignore") as f:
        cm = f.read()

    # 运行期：janus_xxx = std::clamp(..., lo, hi);
    # ★ `.+?` 而不是 `[^,]+`：clamp 的第一个参数里本身就带逗号
    #   （get_long("", "janus_mode", 0)）——用 [^,]+ 会一个键都匹配不到，
    #   而"一个都没比"如果算通过，这个检查就成了摆设（本轮踩过一次）。
    run = pairs(cfg,
                r'janus_([a-z_0-9]+)\s*=\s*std::clamp\(.+?,\s*(-?\d+)\s*,\s*(-?\d+)\s*\)')
    # 界面 getter：janusClamp(m_settings->value("Hardware/janus_xxx", d).toInt(), lo, hi)
    # ★ 必须用 `.*?` 而不是 `[^)]*`：value(...) 后面还跟着 `.toInt()`，
    #   中间有右括号，用 [^)]* 会一个 getter 都匹配不到（比不过就等于没检查）。
    ui_get = pairs(cm,
                   r'janusClamp\(m_settings->value\("Hardware/janus_([a-z_0-9]+)".*?,\s*'
                   r'(-?\d+)\s*,\s*(-?\d+)\s*\)')
    # 界面 setter：setValue("Hardware/janus_xxx", janusClamp(v, lo, hi))
    ui_set = pairs(cm,
                   r'setValue\("Hardware/janus_([a-z_0-9]+)",\s*janusClamp\([^,]+,\s*'
                   r'(-?\d+)\s*,\s*(-?\d+)\s*\)')

    if not run:
        print("  \033[31mFAIL\033[0m 一个配置键都没解析出来（检查本身失效了，别再信它）")
        return 1

    bad = []
    for key, bounds in sorted(run.items()):
        if key not in ui_get:
            bad.append("界面 getter 没有夹取 janus_%s（运行期是 %s）" % (key, bounds))
        elif ui_get[key] != bounds:
            bad.append("janus_%s 夹取范围不一致：运行期=%s 界面 getter=%s"
                       % (key, bounds, ui_get[key]))
        if key not in ui_set:
            bad.append("界面 setter 没有夹取 janus_%s（非法值会落盘）" % key)
        elif ui_set[key] != bounds:
            bad.append("janus_%s setter 夹取范围不一致：运行期=%s 界面 setter=%s"
                       % (key, bounds, ui_set[key]))

    if bad:
        print("  \033[31mFAIL\033[0m 配置键夹取口径不一致：")
        for line in bad[:8]:
            print("        " + line)
        return 1

    print("  \033[32mOK\033[0m   配置键夹取口径一致（%d 个数值键，getter 与 setter 都对比过）"
          % len(run))
    return 0


if __name__ == "__main__":
    sys.exit(main())
