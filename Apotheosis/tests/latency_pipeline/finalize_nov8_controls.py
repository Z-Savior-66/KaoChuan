"""Verify the protected release, scoped checks and zero-address API12 firmware."""
from pathlib import Path
import hashlib
import json
import re
import shutil
import struct

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "build/local-release/pipeline-checks"
FW = Path("D:/Kaochuan/tool/janus-maintenance/build/firmware")


def read(path):
    data = path.read_bytes()
    return data.decode("utf-16" if data.startswith(b"\xff\xfe") else "utf-8-sig", errors="replace")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def main():
    records = json.loads(read(OUT / "nov8-checks.json"))
    assert len(records) == 19 and all(r["exit_code"] == 0 for r in records)
    native = json.loads(read(OUT / "nov8-native-checks.json"))
    assert native[0]["exit_code"] == native[1]["exit_code"] == 0 and native[2]["exit_code"] == 8
    native_log = read(OUT / "nov8-native-test.log")
    assert "1 tests failed out of 37" in native_log and "test_net_bridge.cpp, line 52" in native_log
    firmware_checks = json.loads(read(OUT / "requested-checks-results.json"))["firmware"]
    assert firmware_checks and all(r["exit_code"] == 0 for r in firmware_checks)
    for r in records + native + firmware_checks:
        assert sha(Path(r["log"])) == r["sha256"], r["name"]
    counts = {}
    for name, pattern in (("requested_features_check", r"features: (\d+) checks"),
                          ("layout_delay_check", r"delay: (\d+) cases"),
                          ("dhz_recovery_check", r"recovery: (\d+) checks")):
        counts[name] = int(re.search(pattern, read(OUT / ("nov8-" + name + ".log"))).group(1))
    assert counts == dict(requested_features_check=222, layout_delay_check=41, dhz_recovery_check=303)
    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(read(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["nativeSha256"] != state["protectedSha256"]
    assert sha(ROOT / "Apotheosis/client/launcher/protect/apotheosis.vmp") == state["projectSha256"].upper()
    assert "VMP executable ready:" in read(OUT / "nov8-main-build-final.log")
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    sections = [data[table+40*i:table+40*i+8].split(b"\0")[0].decode("ascii", errors="replace")
                for i in range(struct.unpack_from("<H", data, pe+6)[0])]
    assert any(s.startswith(".apth") for s in sections)
    # Decode all Intel HEX addressing records; default delivery must start at zero.
    memory = {}
    base = 0
    eof = False
    for line in read(FW / "obj/km002.hex").splitlines():
        row = bytes.fromhex(line[1:])
        assert line.startswith(":") and len(row) == row[0]+5 and sum(row) % 256 == 0
        n, offset, kind = row[0], int.from_bytes(row[1:3], "big"), row[3]
        payload = row[4:4+n]
        if kind == 0:
            for i, value in enumerate(payload):
                addr = base+offset+i
                assert addr not in memory or memory[addr] == value
                memory[addr] = value
        elif kind == 1:
            assert n == 0
            eof = True
        elif kind in (2, 4):
            assert n == 2
            base = int.from_bytes(payload, "big") << (4 if kind == 2 else 16)
        else:
            assert kind in (3, 5)
    binary = FW / "obj/km002.bin"
    assert eof and min(memory) == 0 and max(memory)+1 == binary.stat().st_size
    assert bytes(memory[i] for i in range(len(memory))) == binary.read_bytes()
    fw_manifest = json.loads(read(FW / "build-manifest.json"))
    assert fw_manifest["primary_flash_base"] == 0
    assert sha(FW / "obj/km002.hex") == fw_manifest["primary_hex_sha256"].upper()
    fw_log = read(OUT / "requested-firmware-build.log")
    assert "15 enabled/core interrupt vectors" in fw_log
    ram = int(re.findall(r"RAM:\s+(\d+)\s+B", fw_log)[-1])
    delivery = FW / "obj/Janus1.24.hex"
    shutil.copyfile(FW / "obj/km002.hex", delivery)
    assert sha(delivery) == sha(FW / "obj/km002.hex")
    assert sha(FW / "obj/Janus1.23.hex") == "E5E0674570F4E4D4FD5E17848F595A9D39E2687FBD8C178BC522D88903516AE8"
    assert sha(ROOT / "Release/ApotheosisModelTool.exe") == "A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    removed = [OUT / "ui/layout_delay_check.exe", OUT / "ui/CMakeFiles/layout_delay_check.dir/test_layout_delay.cpp.obj",
               OUT / "ui/CMakeFiles/layout_delay_check.dir/layout_delay_check_autogen/mocs_compilation.cpp.obj"]
    assert all(not p.exists() for p in removed)
    source_paths = ["Apotheosis/src/config/config.h", "Apotheosis/src/config/config.cpp",
                    "Apotheosis/src/keyboard/hotkey_selection.h", "Apotheosis/src/runtime/aim_loop.cpp",
                    "Apotheosis/src/runtime/aim_loop_config.cpp", "Apotheosis/src/control/controller_contract.h",
                    "Apotheosis/src/control/recovered_aim_controller.cpp", "Apotheosis/src/control/world_types.h",
                    "Apotheosis/src/mouse/janus_driver.cpp", "Apotheosis/qt_ui/pages/AimSettingsPage.cpp",
                    "Apotheosis/qt_ui/pages/AutoCapturePage.cpp", "Apotheosis/qt_ui/pages/HeadBodyFusionPage.cpp",
                    "Apotheosis/qt_ui/pages/WorldModelPage.cpp", "Apotheosis/qt_ui/pages/HardwarePage.cpp",
                    "Apotheosis/qt_ui/widgets/GamepadMappingWidget.cpp", "Janus/firmware/User/gamepad.h",
                    "Janus/firmware/User/gamepad.c", "Janus/firmware/User/dev_hid.c", "Janus/firmware/User/dispatch.c",
                    "Janus/firmware/User/cfg_store.c", "Janus/firmware/User/proto.h", "Janus/firmware/User/app_cfg.h",
                    "Janus/host/janus/janus_connection.cpp", "Janus/host/janus/janus_proto.h", "Janus/host/janus/janus_proto.cpp"]
    source_paths += ["Apotheosis/tests/latency_pipeline/test_requested_features.cpp", "Apotheosis/tests/latency_pipeline/test_layout_delay.cpp",
                     "Apotheosis/tests/latency_pipeline/test_dhz.cpp", "Apotheosis/tests/latency_pipeline/test_response_ui.cpp",
                     "Apotheosis/tests/world_model_tests/test_ui.cpp", "Apotheosis/tests/janus_control/test_control.cpp",
                     "Janus/firmware/tests/test_dispatch.c", "Janus/firmware/tests/test_config_safety.c", "Janus/firmware/tests/verify_janus_proto.cpp",
                     "Janus/firmware/tests/test_eth_runtime.c", "Janus/firmware/tests/stubs-lite/test_link_stub.c",
                     "Apotheosis/tests/latency_pipeline/run_nov8_controls.py", "Apotheosis/tests/latency_pipeline/finalize_nov8_controls.py"]
    manifest = dict(date="2026-11-08", feature="Hotkey/class controls, capture key picker, DHZ status and delayed Janus layout",
                    status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                    exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state, pe_sections=sections,
                    counts=counts, tests=records, native_tests=native,
                    firmware=dict(path=str(delivery), api=12, flash_extension=5, size=binary.stat().st_size,
                                  hex_sha256=sha(delivery), binary_sha256=sha(binary), base=0, ram_with_stack=ram,
                                  ram_limit=138240, checks=firmware_checks),
                    sources=[dict(path=p, sha256=sha(ROOT / p)) for p in source_paths],
                    cleanup=dict(status="three_named_new_layout_test_artifacts_removed", paths=list(map(str, removed))),
                    limits=["No physical DHZ/Janus/USB/game verification and no flashing",
                            "User confirmed yellow sender-ready status; existing UDP sender already did not wait for a response",
                            "DHZ transport readiness does not confirm IP/Port/Rand or physical button reports",
                            "Nonzero layout delay requires API12; older API rejected before configuration writes",
                            "Historical janus_net_bridge assertion at line 52 reproduced; motion_timing failure not rerun or hidden"],
                    build_log=dict(path=str(OUT / "nov8-main-build-final.log"), sha256=sha(OUT / "nov8-main-build-final.log")))
    target = OUT / "nov8-controls-validation.json"
    target.write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    current = OUT / "validation.json"
    previous = json.loads(read(current))
    if previous.get("feature") != manifest["feature"]:
        manifest["previous_validation"] = previous
    else:
        manifest["previous_validation"] = previous.get("previous_validation", {})
    current.write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f"""本批热键/类别/自动采集/布局延迟验证（2026-11-08）
交付：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
固定 build-vmp.ps1，原 VMP 工程，原生/保护哈希和 .apth 段核验通过。

头身融合：全局总开关保留，各瞄准热键分别允许，旧配置默认允许。
自动采集：强制采集改为中文勾选列表，鼠标左键在首项，可多选；旧绑定保留；仍遵守间隔和原采集门控。
启停热键：同配置组中设置启停键的组互斥；未设置的组不动；再按当前键可关闭。保存状态多开时保留列表首个。
Y 弱化：每热键 0..100% 上边界（0框底/50框中/100框顶），类别独立允许；总开关和开火条件仍适用。旧配置100%、类别允许。
世界模型：距离分段瞄点按所选目标类别允许/关闭，不按实体代表类别误关；默认/第二/开镜 XY 切换和保存通过。
DHZ：用户确认黄色等待鼠标回报。原发送连接无需响应，未改线协议；界面分别显示 UDP 发送就绪与按键回读。无回报仍可发送，未收到回报保持物理按键未知。
布局延迟：0..5000ms、默认0；等待期间保留原布局和响应，松开后仍生效，再按取消；实际切换时一起更新布局/响应；非零需 API12。

222 项瞄准/互斥/三PID及三档距离类别/INI检查，41 个布局延迟用例，303 项 DHZ UDP 回环通过。
Janus dispatch 2081 项、协议交叉460项、Flash v5往返及v1/v2/v3/v4迁移通过。
Qt 选择/保存重开、自动采集回归、世界模型/控制器回归通过；Janus UI/控制 CTest 4/4。
Janus 完整 CTest 36/37；janus_net_bridge 在 test_net_bridge.cpp:52 断言旧 Raw 帧失败，保留。历史 motion_timing 失败未重测。
配套固件：{delivery}
API12 / Flash扩展v5；零地址0..{binary.stat().st_size-1}，载荷{binary.stat().st_size}字节，HEX/BIN一致，15中断向量通过。
HEX SHA256：{sha(delivery)}
含8192栈静态RAM：{ram}/138240字节。
未刷实体板，未验证真实DHZ/USB/游戏或布局延迟手感，不宣称帧率/延迟收益。旧1.23和模型加密器哈希未变。
仅清理本次新增布局专项EXE及两个对象；原增量缓存、原生EXE与哈希保留。未上传/部署、改采集卡/显示或冻结组件。
入口：tests/latency_pipeline/run_nov8_controls.py、finalize_nov8_controls.py。
"""
    (OUT / "热键类别与布局延迟验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps(dict(exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), firmware=str(delivery),
                          firmware_sha256=sha(delivery), ram=ram), ensure_ascii=False))


if __name__ == "__main__":
    main()
