"""Verify the idempotent hotkey selector release and retain validation history."""
import json
from pathlib import Path
import re
import struct
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from finalize_nov8_controls import ROOT, OUT, read, sha


def main():
    checks = json.loads(read(OUT / "hotkey-select-checks.json"))
    assert len(checks) == 3 and all(record["exit_code"] == 0 for record in checks)
    for record in checks:
        assert sha(Path(record["log"])) == record["sha256"]
    count = int(re.search(r"features: (\d+) checks", read(OUT / "hotkey-select-features.log")).group(1))
    assert count == 320
    assert "180 mouse routing cases" in read(OUT / "hotkey-select-input-routing.log")
    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(read(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["protectedSha256"] != state["nativeSha256"]
    assert sha(ROOT / "Apotheosis/client/launcher/protect/apotheosis.vmp") == state["projectSha256"].upper()
    log = OUT / "hotkey-select-release-build.log"
    assert "VMP executable ready:" in read(log)
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    sections = [data[table+40*i:table+40*i+8].split(b"\0")[0].decode("ascii", errors="replace")
                for i in range(struct.unpack_from("<H", data, pe+6)[0])]
    assert any(section.startswith(".apth") for section in sections)
    firmware = Path("D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.25.hex")
    assert sha(firmware) == "B26B19CFACA8120AA555AF0DD13F7A67E3EFC7A1905301CF34602385FCDB1030"
    assert sha(ROOT / "Release/ApotheosisModelTool.exe") == "A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    paths = ["Apotheosis/src/keyboard/hotkey_selection.h", "Apotheosis/src/config/config.h",
             "Apotheosis/qt_ui/pages/AimSettingsPage.cpp", "Apotheosis/tests/latency_pipeline/test_requested_features.cpp",
             "Apotheosis/tests/latency_pipeline/run_hotkey_select.py", "Apotheosis/tests/latency_pipeline/finalize_hotkey_select.py"]
    result = dict(date="2026-11-08", feature="Idempotent mutually exclusive hotkey profile selection",
                  status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                  exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state, pe_sections=sections,
                  build_entry="build-vmp.ps1", build_log=dict(path=str(log), sha256=sha(log)),
                  checks=checks, feature_checks=count, input_routing_cases=180,
                  semantics=["Selecting 1 enables only profile 1 among profiles with selector keys in the current config group",
                             "Selecting 2 enables only profile 2 among the same selector profiles",
                             "Repeating the current selector key or holding/releasing it leaves the selection unchanged",
                             "Profiles without selector keys and profiles in other config groups retain their states",
                             "An empty profile with aim control and automatic trigger disabled can be selected to leave rifle/sniper profiles"],
                  compatibility="INI field enable_toggle_key and existing saved keys remain compatible; UI now labels the selector accurately",
                  firmware=dict(path=str(firmware), sha256=sha(firmware), changed=False, rebuild_required=False),
                  cleanup="No new native helper target or runtime environment; QTemporaryDir fixtures removed automatically; retained caches preserved",
                  limits=["No actual device, USB or game verification",
                          "Previous motion_timing and janus_net_bridge failures were not rerun or hidden",
                          "Empty-off profile affects the configured selector set; unbound profiles retain the user's requested independent behavior",
                          "Existing deactivation path was read to confirm queue clearing and held-button release; no new claim of hardware timing"],
                  sources=[dict(path=p, sha256=sha(ROOT / p)) for p in paths])
    (OUT / "hotkey-select-validation.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    index = OUT / "validation.json"
    previous = json.loads(read(index))
    result["previous_validation"] = previous.get("previous_validation", {}) if previous.get("feature") == result["feature"] else previous
    index.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f"""热键互斥选择及重复按键修正验证（2026-11-08）
主程序：{exe}
大小：{exe.stat().st_size}字节
SHA256：{sha(exe)}
按1选择1，关闭同配置组内其他有切换键的组；按2选择2。重复按当前键保持不变，不再关闭当前组。
长按不重复，松开不改变选择；未设置切换键的组（包括None）及其它配置组保持原状态。
旧INI字段enable_toggle_key及键值兼容；界面改名“本热键切换键（互斥选择）”，说明重复按无变化。
截图补充场景：新建“关闭”空白组，设置第三个切换键，瞄准控制与自动扳机都关闭；选中此组可退出步枪/狙击组，再按1/2恢复相应组。未设切换键的组仍不受影响。
320项功能/配置检查通过，包含1/1/2/2重复、同键绑定实际选组、未设键启用与停用状态、其它配置组、空白关闭组及INI重开；180项生产输入路由回归通过。
已核对现有空白组退激活路径会清理排队移动及释放已持有鼠标键；本次未改此路径或宣称硬件时延结果。
固定build-vmp.ps1构建，原VMP工程/原生/保护哈希及.apth通过。未构建/刷写固件，现有Janus1.25 HEX哈希不变，无需因本次热键修正更新固件。
旧motion_timing与janus_net_bridge失败未重测或掩盖。未修改PID/布局延迟/DHZ/采集/显示或冻结授权、启动器、加密器、服务器；未部署。
没有新增原生辅助测试目标或第二运行环境，临时QTemporaryDir自动清理，原增量缓存保留。
证据hotkey-select-validation.json、hotkey-select-*.log；validation.json保留previous_validation。
入口tests/latency_pipeline/run_hotkey_select.py、finalize_hotkey_select.py。
"""
    (OUT / "热键互斥选择修正验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps(dict(exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), feature_checks=count), ensure_ascii=False))


if __name__ == "__main__":
    main()
