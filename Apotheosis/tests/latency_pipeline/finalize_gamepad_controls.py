"""Verify triple X input/forced-layout protected delivery without flashing devices."""
import json
from pathlib import Path
import re
import shutil
import struct
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from finalize_nov8_controls import ROOT, OUT, FW, read, sha


def main():
    records = json.loads(read(OUT / "gamepad-controls-checks.json"))
    assert len(records) == len({r["name"] for r in records}) == 16
    for record in records:
        assert sha(Path(record["log"])) == record["sha256"], record["name"]
        assert record["exit_code"] == (8 if record["name"] == "native-test" else 0), record["name"]
    native = read(OUT / "gamepad-controls-native-test.log")
    assert "1 tests failed out of 37" in native and "test_net_bridge.cpp, line 52" in native
    assert "152 checks" in read(OUT / "gamepad-controls-gamepad_controls_check.log")
    assert "1098 checks" in read(OUT / "gamepad-controls-layout_delay_check.log")
    assert "98 checks, 0 failures" in read(OUT / "gamepad-controls-mapping-render.log")
    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(read(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["nativeSha256"] != state["protectedSha256"]
    assert sha(ROOT / "Apotheosis/client/launcher/protect/apotheosis.vmp") == state["projectSha256"].upper()
    build = OUT / "gamepad-controls-release-build-final.log"
    assert "VMP executable ready:" in read(build)
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe+20)[0]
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
    fw_log = read(OUT / "gamepad-controls-firmware-build.log")
    assert "15 enabled/core interrupt vectors" in fw_log
    ram = int(re.findall(r"RAM:\s+(\d+)\s+B", fw_log)[-1])
    assert ram < 138240
    assert sha(FW / "obj/Janus1.25.hex") == "B26B19CFACA8120AA555AF0DD13F7A67E3EFC7A1905301CF34602385FCDB1030"
    assert sha(ROOT / "Release/ApotheosisModelTool.exe") == "A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    delivery = FW / "obj/Janus1.26.hex"
    shutil.copyfile(FW / "obj/km002.hex", delivery)
    assert sha(delivery) == sha(FW / "obj/km002.hex")
    artifacts = []
    for target, source in (("gamepad_controls_check", "test_gamepad_controls.cpp"), ("layout_delay_check", "test_layout_delay.cpp")):
        artifacts += [OUT / "ui" / (target+".exe"), OUT / "ui/CMakeFiles" / (target+".dir") / (source+".obj"),
                      OUT / "ui/CMakeFiles" / (target+".dir") / (target+"_autogen/mocs_compilation.cpp.obj")]
    assert all(not path.exists() for path in artifacts)
    sources = ["Apotheosis/qt_ui/widgets/GamepadMappingWidget.cpp", "Apotheosis/src/mouse/janus_driver.cpp",
               "Janus/firmware/User/gamepad.h", "Janus/firmware/User/gamepad.c", "Janus/firmware/User/dev_hid.h",
               "Janus/firmware/User/dev_hid.c", "Janus/firmware/User/cfg_store.c", "Janus/firmware/User/dispatch.c",
               "Janus/firmware/User/proto.h", "Janus/firmware/User/app_cfg.h", "Janus/host/janus/janus_proto.h",
               "Janus/host/janus/janus_proto.cpp", "Janus/host/janus/janus_connection.cpp",
               "Apotheosis/tests/latency_pipeline/test_gamepad_controls.cpp", "Apotheosis/tests/latency_pipeline/test_response_ui.cpp",
               "Apotheosis/tests/janus_control/test_control.cpp", "Apotheosis/tests/janus_control/test_mapping_ui.cpp",
               "Janus/firmware/tests/test_config_safety.c", "Janus/firmware/tests/test_dispatch.c", "Janus/firmware/tests/verify_janus_proto.cpp",
               "Janus/firmware/tests/stubs-lite/test_link_stub.c", "Janus/firmware/tests/test_eth_runtime.c",
               "Apotheosis/tests/latency_pipeline/run_gamepad_controls.py", "Apotheosis/tests/latency_pipeline/finalize_gamepad_controls.py"]
    images = [OUT / "gamepad-controls-mapping/mapping-x-triple.png", OUT / "gamepad-controls-ui.png.force.png"]
    result = dict(date="2026-11-09", feature="Triple X sources and forced normal/swapped gamepad layouts",
                  status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                  exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state, pe_sections=sections,
                  build_entry="build-vmp.ps1", build_log=dict(path=str(build), sha256=sha(build)), checks=records,
                  firmware=dict(path=str(delivery), api=14, flash_extension=7, base=0, payload_size=binary.stat().st_size,
                                sha256=sha(delivery), binary_sha256=sha(binary), ram_with_8192_stack=ram),
                  changes=["X now exposes three independent input sources in basic mapping; existing first/second bindings remain at their original legacy offsets",
                           "Third X source participates in any-held/all-released semantics and maps to LT under the swapped layout",
                           "Separate physical hotkeys force normal or swapped layout immediately and cancel pending ordinary toggles",
                           "Forced selection is idempotent, persists after release, and suppresses ordinary toggles while held; simultaneous force keys choose normal",
                           "API14 transmits X-third/force-normal/force-swapped in a three-byte extension; unsupported old firmware is rejected before writes",
                           "Flash v7 and INI/HEX retain both Janus roles; prior v1..v6 settings preserve old bindings and default added controls to unbound"],
                  counts=dict(controls=152, delay=1098, mapping_ui=98, dispatch=2108, protocol=468, janus_control_ctest="4/4", native_ctest="36/37"),
                  sources=[dict(path=p, sha256=sha(ROOT / p)) for p in sources],
                  images=[dict(path=str(path), sha256=sha(path)) for path in images],
                  cleanup=dict(status="six_named_controls_and_layout_test_artifacts_removed", paths=list(map(str, artifacts))),
                  limits=["No board flashing, real USB/game/power-cycle verification or latency claims",
                          "Historical janus_net_bridge test_net_bridge.cpp:52 failure reproduced and retained; historical motion_timing failure not rerun",
                          "No change to aim/PID/hotkey profile selection, capture, display or frozen launcher/authorization/model-tool/server components"])
    (OUT / "gamepad-controls-validation.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    index = OUT / "validation.json"
    previous = json.loads(read(index))
    result["previous_validation"] = previous.get("previous_validation", {}) if previous.get("feature") == result["feature"] else previous
    index.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f"""手柄X三来源与强制布局验证（2026-11-09）
主程序：{exe}
大小：{exe.stat().st_size}字节
SHA256：{sha(exe)}
固定build-vmp.ps1，原VMP项目、原生/保护哈希及.apth核验通过。
X基础映射与Y一样有三个输入来源及第二/第三录入按钮，任一按住即触发，全部松开才释放；原X第一、第二来源仍在原字段，旧绑定不迁走。切换布局后X三来源对应LT。
强制常规/强制切换各有一个快捷键，使用Janus原始键鼠输入。按下立即选定对应布局及响应并取消待执行的普通延迟切换；重复按不翻转，松开保持，按住时优先于普通切换。同时按两个强制键时常规优先。
默认两个强制键未绑定；现有8键逐键延迟规则保留。新功能需API14，旧API在写配置前拒绝不支持配置。
152项新控制检查、1098项原逐键延迟、98项真实Qt映射交互/录入/预览及渲染检查通过；INI/HEX保存重开、主副角色隔离、API13拒绝/API14收发失败分支通过。
dispatch2108项、协议交叉468项、Flash v7往返及v1/v2/v3/v4/v5/v6迁移通过。
Janus UI/控制CTest4/4；完整36/37，仍为test_net_bridge.cpp:52旧Raw帧断言失败。旧motion_timing未重测或改写。
配套固件：{delivery}
API14 / Flash扩展v7；零地址0..{binary.stat().st_size-1}，载荷{binary.stat().st_size}字节，HEX/BIN一致，15中断向量通过。
HEX SHA256：{sha(delivery)}
含原8192栈静态RAM：{ram}/138240字节。
未刷实体板或验收真实USB/游戏/断电/手感，不宣称端到端延迟收益。旧1.25与模型加密器哈希不变。
未改瞄准PID/热键互斥选择、采集/显示及冻结授权/启动器/加密器/服务器；未上传或部署。
仅清理本次两个专项EXE与四个对象，原增量缓存保留。
证据gamepad-controls-validation.json、gamepad-controls-*.log与页面图；validation.json保留previous_validation。
入口tests/latency_pipeline/run_gamepad_controls.py、finalize_gamepad_controls.py。
"""
    (OUT / "手柄X三来源与强制布局验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps(dict(exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), firmware=str(delivery),
                          firmware_sha256=sha(delivery), payload_size=binary.stat().st_size, ram=ram), ensure_ascii=False))


if __name__ == "__main__":
    main()
