"""Verify the protected EXE and zero-address firmware, and preserve validation history."""
from pathlib import Path
import hashlib
import json
import re
import shutil
import struct

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "build/local-release/pipeline-checks"
FIRMWARE = Path("D:/Kaochuan/tool/janus-maintenance/build/firmware")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def text(path):
    raw = path.read_bytes()
    return raw.decode("utf-16" if raw.startswith(b"\xff\xfe") else "utf-8-sig", errors="replace")


def main():
    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(text(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["protectedSha256"] != state["nativeSha256"]
    raw = exe.read_bytes()
    pe = struct.unpack_from("<I", raw, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", raw, pe + 20)[0]
    sections = [raw[table + 40 * i:table + 40 * i + 8].split(b"\0")[0].decode("ascii", errors="replace")
                for i in range(struct.unpack_from("<H", raw, pe + 6)[0])]
    assert any(section.startswith(".apth") for section in sections)
    assert "VMP executable ready:" in text(OUT / "requested-main-build-final.log")

    results = json.loads(text(OUT / "requested-checks-results.json"))
    for stage in ("aim", "firmware"):
        assert results[stage] and all(record["exit_code"] == 0 for record in results[stage])
    failures = [record for record in results["janus"] if record["exit_code"]]
    assert len(failures) == 1 and failures[0]["name"] == "janus-native-test"
    native_tests = text(OUT / "janus-native-test.log")
    assert "1 tests failed out of 37" in native_tests and "janus_net_bridge" in native_tests
    assert "janus_gamepad_input" in native_tests
    for stage in results.values():
        for record in stage:
            assert sha(Path(record["log"])) == record["sha256"], record["name"]
    required = {
        "requested-pid-isolation.log": ["PASS 14400 pre-split complete-controller steps", "PASS PID isolation: 290636 checks", "PASS PID modes: 470187 checks"],
        "requested-control-regression.log": ["fixed contract adds 0", "PASS exact 2D/3D control equivalence", "PASS all six world-perception algorithm switches"],
        "requested_features_check.log": ["82 checks"],
        "janus_watchdog_check.log": ["after exactly 3 failed replies"],
        "net_keyboard_check.log": ["closing one preserves the other"],
        "input_routing.log": ["real rule executor", "180 mouse routing cases"],
        "requested-mapping-render.log": ["0 failures"],
        "requested-firmware-build.log": ["15 enabled/core interrupt vectors", "Full firmware image"],
    }
    for name, needles in required.items():
        body = text(OUT / name)
        assert all(needle in body for needle in needles), name

    ram_bytes = int(re.findall(r"RAM:\s+(\d+)\s+B", text(OUT / "requested-firmware-build.log"))[-1])
    firmware_manifest = json.loads(text(FIRMWARE / "build-manifest.json"))
    assert firmware_manifest["primary_flash_base"] == 0
    binary = (FIRMWARE / "obj/km002.bin").read_bytes()
    memory = {}
    base = 0
    ended = False
    source_hex = FIRMWARE / "obj/km002.hex"
    for line in text(source_hex).splitlines():
        assert line.startswith(":")
        row = bytes.fromhex(line[1:])
        assert len(row) == row[0] + 5 and sum(row) % 256 == 0
        count, offset, kind = row[0], int.from_bytes(row[1:3], "big"), row[3]
        data = row[4:4 + count]
        if kind == 0:
            for i, value in enumerate(data):
                address = base + offset + i
                assert address not in memory or memory[address] == value
                memory[address] = value
        elif kind == 1:
            assert not count
            ended = True
        elif kind == 2:
            assert count == 2
            base = int.from_bytes(data, "big") << 4
        elif kind == 4:
            assert count == 2
            base = int.from_bytes(data, "big") << 16
        else:
            assert kind in (3, 5)
    assert ended and min(memory) == 0 and max(memory) + 1 == len(binary)
    assert bytes(memory[i] for i in range(len(binary))) == binary
    assert sha(source_hex) == firmware_manifest["primary_hex_sha256"].upper()
    delivery = FIRMWARE / "obj/Janus1.23.hex"
    shutil.copyfile(source_hex, delivery)
    assert sha(delivery) == sha(source_hex)

    features_path = OUT / "requested-features.json"
    features = json.loads(text(features_path))
    features["status"] = "software_checked_hardware_pending"
    hardware = {"dual_devices", "y_weakening", "gamepad_macros", "janus_reconnect", "dual_gamepad", "physical_gamepad", "layout_keys", "layout_passthrough"}
    for item in features["items"]:
        item["status"] = "software_checked_hardware_pending" if item["id"] in hardware else "software_checked"
    if not any(item["id"] == "rs_mapping" for item in features["items"]):
        features["items"].append(dict(id="rs_mapping", request="恢复基础映射中的右摇杆 RS/R3 按下", status="software_checked"))
    features["backend_limits"] = ["CPBOX SDK provides mouse only; keyboard selection reports unsupported", "Makcu keyboard requires the existing binary keyboard firmware", "Other backends retain their actual protocol capabilities"]
    features_path.write_text(json.dumps(features, ensure_ascii=False, indent=2), encoding="utf-8")

    cleanup_path = OUT / "requested-cleanup-status.json"
    cleanup = json.loads(text(cleanup_path)) if cleanup_path.exists() else {"status": "not_run"}
    sources = ["Apotheosis/src/config/config.h", "Apotheosis/src/config/config.cpp", "Apotheosis/src/control/recovered_aim_controller.cpp",
               "Apotheosis/src/runtime/aim_loop.cpp", "Apotheosis/src/runtime/janus_watchdog.cpp", "Apotheosis/src/Apotheosis.cpp",
               "Apotheosis/src/mouse/role_driver.h", "Apotheosis/src/mouse/net_keyboard_driver.cpp", "Apotheosis/src/keyboard/keyboard_listener.cpp",
               "Apotheosis/src/keyboard/hotkey_blocking.cpp", "Apotheosis/src/macro/macro_engine.cpp", "Apotheosis/src/crosshair/crosshair_runtime.cpp",
               "Apotheosis/qt_ui/pages/AimSettingsPage.cpp", "Apotheosis/qt_ui/pages/JanusControlPage.cpp", "Apotheosis/qt_ui/widgets/GamepadMappingWidget.cpp",
               "Apotheosis/qt_ui/widgets/AimControllerFile.h", "Apotheosis/qt_ui/hardware/SecondaryBoxWidget.cpp", "Apotheosis/qt_ui/hardware/JanusRoleSettings.h",
               "Janus/firmware/User/gamepad.c", "Janus/firmware/User/host_hid.c", "Janus/firmware/User/hid_report_map.c", "Janus/firmware/User/cfg_store.c",
               "Janus/host/janus/janus_connection.cpp", "Apotheosis/tests/latency_pipeline/run_requested_features.py", "Apotheosis/tests/latency_pipeline/finalize_requested_features.py"]
    manifest = dict(date="2026-11-07", status="PROTECTED_BUILD_AND_NEW_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                    exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), native_sha256=state["nativeSha256"],
                    build_entry="build-vmp.ps1", build_state=state, pe_sections=sections, features=features,
                    firmware=dict(path=str(delivery), sha256=sha(delivery), binary_bytes=len(binary), address_min=0, address_max=len(binary)-1,
                                  api=11, flash_extension=4, irq_vectors=15, ram_bytes=ram_bytes, stack_reserved_bytes=8192, flashed=False),
                    checks=results, cleanup=cleanup,
                    controller_checks=dict(isolation_assertions=290636, historical_assertions=470187, comparison_steps=14400, world_and_empty_frame="passed"),
                    known_failures=[dict(test="motion_timing", state="previously recorded; not rerun or changed", steady=44.8129, threshold=40),
                                    dict(test="janus_net_bridge", state="current CTest failure at test_net_bridge.cpp:52, legacy RawMouseFrame expectation; this task did not modify the bridge output path", native_ctest="36/37")],
                    limits=["No hardware flashing, physical-controller USB interoperability, dual-Janus game, recoil feel, power-cycle or end-to-end timing validation",
                            "Two Janus devices output two separate gamepads; game-side aggregation/support remains unverified",
                            "Generic USB HID/DirectInput input only; private Xbox protocols, Bluetooth and receivers not verified",
                            "CPBOX keyboard unsupported by existing SDK; backend capability limits are explicit"],
                    sources={name:sha(ROOT/name) for name in sources})
    (OUT / "requested-features-validation.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    index = OUT / "validation.json"
    previous = json.loads(text(index)) if index.exists() else None
    if previous and previous.get("sha256") != manifest["sha256"]:
        manifest["previous_validation"] = previous
    elif previous and "previous_validation" in previous:
        manifest["previous_validation"] = previous["previous_validation"]
    index.write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f'''2026-11-07 本批功能与 RS/R3 修复交付

主程序：{exe}
大小：{manifest['size']} 字节
SHA256：{manifest['sha256']}
固定 build-vmp.ps1、原 local-release 缓存及原 VMP 项目完成，原生/保护哈希和 .apth 节验证通过。

配套固件：{delivery}
SHA256：{sha(delivery)}
API 11；Flash 扩展 v4；HEX 零地址 0..{len(binary)-1}，{len(binary)} 字节，逐记录校验且载荷与 BIN 一致，15 个中断向量检查通过。
静态 RAM 含既有 8192 字节栈为 {ram_bytes}/138240 字节（{100*ram_bytes/138240:.2f}%）；本轮没有刷写硬件。

变化：世界模型近/远与三档分别设置 XY；Y 偏移 -1..3；准星 XY 离差按检测画面宽高百分比；
发现目标立即持续开镜；双键优先于单键、双键扳机使用本档参数、页面默认跟随生效热键；
每个热键的独立启停键；开火期间 Y 弱化及框顶限制；三种 PID 数值随算法分别保存，INI/JSON v3 兼容旧配置；
主鼠标/副键盘路由及独立连接；两台 Janus 分别编辑映射、响应、模式快捷键；
8 个键鼠布局切换来源，切换不再吞原映射；基础页面恢复 LS/L3、RS/R3 按下；
标准 USB HID/DirectInput 手柄输入、手柄瞄准和宏触发；Janus 独立健康查询、三次失败重连与日志；
NET 副盒子独立会话、报告、监听和屏蔽所有权；瞄准/Janus 页面按功能归组。

专项检查：82 项瞄准/配置/路由；42 项 PID UI/INI/JSON；双 Janus 页面独立编辑保存重开；
映射页面点击、RS/R3 保存重开；2072 项 dispatch、456 项协议；128 组响应映射；
Flash v4 往返及 v1/v2/v3 迁移；真实 HID 描述符、长度边界、摇杆/按钮/扳机、纯手柄和断开回中；
两角色分别恰好三次健康失败才重连及日志；独立 NET 会话/键盘/回读/屏蔽/超时；
生产输入读取→宏触发判断→规则执行器、180 个原鼠标路由用例均通过（模拟输出）。
PID 隔离 290636、历史控制器 470187 断言通过；有效空帧、动态瞄点、世界模型六向切换回归通过。

完整 Janus CTest 36/37：janus_net_bridge 在 test_net_bridge.cpp:52 仍断言旧 Raw 帧，失败保留；本次未改变其输出路径。
历史 motion_timing 的 steady=44.8129 >40 保留，本次未重测或修改；不称全套测试全绿。

硬件边界：CPBOX SDK 仅有鼠标接口，不能输出键盘；Makcu 键盘需现有二进制键盘固件。
两台 Janus 各输出一只手柄，游戏是否同时接收需实测。真实输入只实现标准 USB HID/DirectInput；
Xbox 私有协议、蓝牙、接收器与具体型号未验证。真实 USB、游戏后坐力/手动下拉手感、断电保存及端到端延迟未验收。
未刷板子，未修改或构建被冻结的启动/授权客户端、模型加密器、服务器，未上传或部署。
临时辅助文件清理状态：{cleanup["status"]}。本轮八个具名辅助脚本/测试 EXE 的逐文件清理被自动审批以 blocked by policy 拒绝，保留在原构建缓存，未用其它方式重试删除。

使用与范围：Apotheosis/docs/控制层调参手册.md 顶部 2026-11-07 节。
复验：run_requested_features.py --stage aim|janus|control|firmware；验收：finalize_requested_features.py。
本目录 requested-features-validation.json、各项日志和 requested-mapping 图片保留证据。
'''
    (OUT / "本批需求与RS修复验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps({key:manifest[key] for key in ("exe", "size", "sha256", "firmware")}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
