"""Verify corrected per-switch delay delivery and retain the preceding validation."""
import json
from pathlib import Path
import re
import shutil
import struct
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from finalize_nov8_controls import ROOT, OUT, FW, read, sha


def main():
    records = json.loads(read(OUT / "layout-keys-checks.json"))
    assert len(records) == 14
    for record in records:
        assert sha(Path(record["log"])) == record["sha256"], record["name"]
        assert record["exit_code"] == (8 if record["name"] == "native-test" else 0)
    native = read(OUT / "layout-keys-native-test.log")
    assert "1 tests failed out of 37" in native and "test_net_bridge.cpp, line 52" in native
    count = int(re.search(r"per-key layout delay: (\d+) checks", read(OUT / "layout-keys-layout_delay_check.log")).group(1))
    assert count == 1098
    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(read(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["nativeSha256"] != state["protectedSha256"]
    assert sha(ROOT / "Apotheosis/client/launcher/protect/apotheosis.vmp") == state["projectSha256"].upper()
    build_log = OUT / "layout-keys-release-build.log"
    assert "VMP executable ready:" in read(build_log)
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    sections = [data[table+40*i:table+40*i+8].split(b"\0")[0].decode("ascii", errors="replace")
                for i in range(struct.unpack_from("<H", data, pe+6)[0])]
    assert any(section.startswith(".apth") for section in sections)
    memory = {}
    base = 0
    ended = False
    for line in read(FW / "obj/km002.hex").splitlines():
        row = bytes.fromhex(line[1:])
        assert line.startswith(":") and len(row) == row[0]+5 and sum(row) % 256 == 0
        length, offset, kind = row[0], int.from_bytes(row[1:3], "big"), row[3]
        payload = row[4:4+length]
        if kind == 0:
            for i, value in enumerate(payload):
                address = base+offset+i
                assert address not in memory or memory[address] == value
                memory[address] = value
        elif kind == 1:
            assert length == 0
            ended = True
        elif kind in (2, 4):
            assert length == 2
            base = int.from_bytes(payload, "big") << (4 if kind == 2 else 16)
        else:
            assert kind in (3, 5)
    binary = FW / "obj/km002.bin"
    assert ended and min(memory) == 0 and max(memory)+1 == binary.stat().st_size
    assert bytes(memory[i] for i in range(len(memory))) == binary.read_bytes()
    fw_manifest = json.loads(read(FW / "build-manifest.json"))
    assert fw_manifest["primary_flash_base"] == 0
    assert sha(FW / "obj/km002.hex") == fw_manifest["primary_hex_sha256"].upper()
    for file in ("gamepad.h", "gamepad.c", "dev_hid.h", "dev_hid.c", "dispatch.c", "cfg_store.c", "proto.h", "app_cfg.h"):
        assert sha(FW / "User" / file) == sha(ROOT / "Janus/firmware/User" / file)
    fw_log = read(OUT / "layout-keys-firmware-build.log")
    assert "15 enabled/core interrupt vectors" in fw_log
    ram = int(re.findall(r"RAM:\s+(\d+)\s+B", fw_log)[-1])
    assert ram < 138240
    assert sha(FW / "obj/Janus1.24.hex") == "4F14CEDC3EC6CD33E63C0A3E45BC6EABDD72048D5D52A56AD7FF92DD5EEC2962"
    assert sha(ROOT / "Release/ApotheosisModelTool.exe") == "A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    delivery = FW / "obj/Janus1.25.hex"
    shutil.copyfile(FW / "obj/km002.hex", delivery)
    assert sha(delivery) == sha(FW / "obj/km002.hex")
    removed = [OUT / "ui/layout_delay_check.exe", OUT / "ui/CMakeFiles/layout_delay_check.dir/test_layout_delay.cpp.obj",
               OUT / "ui/CMakeFiles/layout_delay_check.dir/layout_delay_check_autogen/mocs_compilation.cpp.obj"]
    assert all(not p.exists() for p in removed)
    sources = ["Apotheosis/qt_ui/widgets/GamepadMappingWidget.cpp", "Apotheosis/src/mouse/janus_driver.cpp",
               "Janus/firmware/User/gamepad.h", "Janus/firmware/User/gamepad.c", "Janus/firmware/User/dev_hid.h",
               "Janus/firmware/User/dev_hid.c", "Janus/firmware/User/cfg_store.c", "Janus/firmware/User/dispatch.c",
               "Janus/firmware/User/proto.h", "Janus/firmware/User/app_cfg.h", "Janus/host/janus/janus_proto.h",
               "Janus/host/janus/janus_proto.cpp", "Janus/host/janus/janus_connection.cpp",
               "Apotheosis/tests/latency_pipeline/test_layout_delay.cpp", "Apotheosis/tests/latency_pipeline/test_response_ui.cpp",
               "Apotheosis/tests/janus_control/test_control.cpp", "Janus/firmware/tests/test_config_safety.c",
               "Janus/firmware/tests/test_dispatch.c", "Janus/firmware/tests/verify_janus_proto.cpp",
               "Janus/firmware/tests/stubs-lite/test_link_stub.c", "Janus/firmware/tests/test_eth_runtime.c",
               "Apotheosis/tests/latency_pipeline/run_layout_key_delays.py", "Apotheosis/tests/latency_pipeline/finalize_layout_key_delays.py"]
    result = dict(date="2026-11-08", feature="Per-switch layout delays correcting the previous uniform delay",
                  status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                  exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state, pe_sections=sections,
                  build_entry="build-vmp.ps1", build_log=dict(path=str(build_log), sha256=sha(build_log)),
                  checks=records, delay_checks=count, switch_count=8, delay_range_ms=[0, 5000], default_delay_ms=0,
                  firmware=dict(path=str(delivery), api=13, flash_extension=6, base=0,
                                payload_size=binary.stat().st_size, sha256=sha(delivery), binary_sha256=sha(binary), ram_with_8192_stack=ram),
                  changes=["Each of eight layout-switch input rows has its own delay field",
                           "Physical per-switch edge mask selects the triggering input's delay, including when another key is held",
                           "Same pending key cancels; a different new key replaces the pending request using its own delay; simultaneous edges use list priority",
                           "All eight delays persist independently for primary and secondary Janus profiles",
                           "API13 carries a 16-byte delay table; unequal delays reject API12 before configuration writes",
                           "Legacy uniform delay is copied to all eight entries when migrating API12/Flash v5; older settings remain zero"],
                  limits=["No physical board flashing, power-cycle, USB or game verification",
                          "Historical janus_net_bridge line 52 failure reproduced; historical motion_timing failure not retested",
                          "No changes to the other aim/capture/DHZ features in the preceding batch"],
                  cleanup=dict(status="three_named_layout_test_artifacts_removed", paths=list(map(str, removed))),
                  sources=[dict(path=p, sha256=sha(ROOT / p)) for p in sources])
    (OUT / "layout-keys-validation.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    index = OUT / "validation.json"
    previous = json.loads(read(index))
    result["previous_validation"] = previous.get("previous_validation", {}) if previous.get("feature") == result["feature"] else previous
    index.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f"""逐切换按键独立延迟修正验证（2026-11-08）
已纠正此前统一延迟的理解错误：现在每个触发布局切换的按键各有自己的0..5000ms延迟，默认0，共8行独立保存。
主/副Janus分别保存；旧统一延迟迁移到8行相同初值，之后独立编辑。未修改其它瞄准、采集、DHZ功能。
按下选定键后到时切换布局和响应；松开不取消，长按不重复。同键等待中再按取消；其它切换键的新边沿替换请求并采用新键延迟，同时按多个按列表优先。
逐键检查1098项通过：8键不同值、键盘/鼠标/滚轮、独立物理边沿、持有另一键、0/1/100/5000ms、计时回绕、松开、取消/替换、HID生效边界及旧配置迁移。
Qt八行编辑/INI/HEX/重开及主副角色隔离通过；dispatch2097项、主机固件协议交叉464项、Flash v6八个不同值往返及v1/v2/v3/v4/v5迁移通过。
Janus UI/控制CTest4/4；完整36/37，保留janus_net_bridge test_net_bridge.cpp:52旧Raw帧断言失败。旧motion_timing失败未重测或改写。
主程序：{exe}
大小：{exe.stat().st_size}字节
SHA256：{sha(exe)}
固定build-vmp.ps1构建，原VMP工程/原生/保护哈希及.apth通过。
配套固件：{delivery}
API13 / Flash扩展v6；零地址0..{binary.stat().st_size-1}，载荷{binary.stat().st_size}字节，HEX/BIN一致，15向量通过。
HEX SHA256：{sha(delivery)}
静态RAM含8192栈：{ram}/138240字节。
不同按键延迟需API13；统一相同值兼容API12；旧API写入前拒绝不支持的设置。旧1.24交付未覆盖。
未刷板、未验收真实USB/游戏/断电，不宣称手感或延迟收益。冻结组件、显示、采集卡未改，未上传或部署。
清理本次布局专项EXE和两个对象，保留原增量缓存。
证据layout-keys-validation.json、layout-keys-*.log、layout-keys-ui.png.per-key.png。
入口tests/latency_pipeline/run_layout_key_delays.py、finalize_layout_key_delays.py。
"""
    (OUT / "逐切换键独立延迟验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps(dict(exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), firmware=str(delivery),
                          firmware_sha256=sha(delivery), payload_size=binary.stat().st_size, ram=ram), ensure_ascii=False))


if __name__ == "__main__":
    main()
