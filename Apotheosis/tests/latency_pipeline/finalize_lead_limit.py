"""Verify the protected lead-limit release and retain the previous release index."""
import json
from pathlib import Path
import re
import struct
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from finalize_nov8_controls import ROOT, OUT, read, sha


def main():
    records = json.loads(read(OUT / "lead-limit-checks.json"))
    assert len(records) == 3 and all(r["exit_code"] == 0 for r in records)
    for r in records:
        assert sha(Path(r["log"])) == r["sha256"]
    ui_log = read(OUT / "lead-limit-pid-ui.log")
    assert "PASS lead 0..5" in ui_log
    count = int(re.search(r"import: (\d+) checks", ui_log).group(1))
    assert count == 1556
    historical = read(OUT / "lead-limit-historical.log")
    assert "PID isolation: 290636 checks" in historical
    assert "PID modes: 470187 checks" in historical
    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(read(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["nativeSha256"] != state["protectedSha256"]
    assert sha(ROOT / "Apotheosis/client/launcher/protect/apotheosis.vmp") == state["projectSha256"].upper()
    build_log = OUT / "lead-limit-release-build.log"
    assert "VMP executable ready:" in read(build_log)
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    sections = [data[table+40*i:table+40*i+8].split(b"\0")[0].decode("ascii", errors="replace")
                for i in range(struct.unpack_from("<H", data, pe+6)[0])]
    assert any(s.startswith(".apth") for s in sections)
    firmware = Path("D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex")
    assert sha(firmware) == "C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F"
    assert sha(ROOT / "Release/ApotheosisModelTool.exe") == "A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    sources = ["Apotheosis/src/control/recovered_pid.h", "Apotheosis/src/control/recovered_pid.cpp",
               "Apotheosis/src/control/pid_parameters.h", "Apotheosis/src/config/config.cpp",
               "Apotheosis/qt_ui/pages/AimSettingsPage.cpp", "Apotheosis/qt_ui/widgets/AimControllerFile.h",
               "Apotheosis/qt_ui/remote/LanTuningServer.cpp", "Apotheosis/docs/控制层调参手册.md",
               "Apotheosis/tests/latency_pipeline/test_pid_ui.cpp", "Apotheosis/tests/latency_pipeline/CMakeLists.txt",
               "Apotheosis/tests/latency_pipeline/run_lead_limit.py", "Apotheosis/tests/latency_pipeline/finalize_lead_limit.py"]
    result = dict(date="2026-11-12", feature="Lead half-box parameter maximum raised from 1 to 5",
                  status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                  exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state, pe_sections=sections,
                  build_entry="build-vmp.ps1", build_log=dict(path=str(build_log), sha256=sha(build_log)),
                  checks=records, ui_config_controller_checks=count, isolation_checks=290636, historical_pid_checks=470187,
                  behavior="Shared maximum 5 across desktop, LAN schema, JSON, INI active/stored banks and runtime sanitization; defaults and existing values retained",
                  semantics="Maximum extra horizontal aimpoint offset = half box width * parameter; formulas unchanged; 5 is a limit, not a forced displacement",
                  firmware=dict(path=str(firmware), sha256=sha(firmware), changed=False, rebuild_required=False),
                  cleanup="Existing test target/cache reused; temporary INI/JSON fixtures removed; historical runner removes its own helpers and original evidence logs are preserved",
                  limits=["No actual device or game validation; no claim of latency or aiming performance improvement",
                          "Historical motion_timing and janus_net_bridge failures were not rerun or hidden",
                          "Desktop and LAN declarations compiled with shared maximum; no full-page interactive or live LAN session test"],
                  sources=[dict(path=p, sha256=sha(ROOT / p)) for p in sources])
    (OUT / "lead-limit-validation.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    index = OUT / "validation.json"
    previous = json.loads(read(index))
    result["previous_validation"] = previous.get("previous_validation", {}) if previous.get("feature") == result["feature"] else previous
    index.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f"""提前量上限 5 验证（2026-11-12）
主程序：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
三种 PID 的默认、第二、开镜三档均支持 0..5，桌面输入、局域网字段声明、INI、JSON 与运行时校验统一上限。
5 表示额外水平瞄点偏移上限为半框宽的 5 倍；原公式、默认 0 及现有配置数值不变，不自动设为 5。
1556 项选择器/INI/JSON/运行时检查通过，覆盖九组 >1 数值保存重开、旧 JSON v1/v2、旧 INI 读取和越界、三种控制器实际输出突破原半框宽上限且保留限幅。
290636 项隔离与 470187 项历史 PID 断言通过，包含 14400 步拆分前控制器、27000 步原 PID、2400 步观测控制器及 12 组 P/FF 闭环对照。原范围算法行为保留。
固定 build-vmp.ps1 构建；原生/保护/原 VMP 项目哈希及 .apth 校验通过。
复用现有测试目标与缓存；临时 INI/JSON 已清理，历史回归辅助产物由原入口清理，旧日志另行保留。
无需更新固件；Janus1.26 HEX 与模型加密器哈希未变。未修改或构建冻结授权/启动器/加密器/服务器，未部署。
旧 motion_timing 与 janus_net_bridge 失败未重测或掩盖。未验收真实设备/游戏或宣称性能收益。
桌面与 LAN 数值声明使用同一上限并编译通过，本次未做完整页面点击或真实 LAN 调参会话。
证据 lead-limit-validation.json、lead-limit-*.log，validation.json 保留 previous_validation。
入口 tests/latency_pipeline/run_lead_limit.py、finalize_lead_limit.py。
"""
    (OUT / "提前量上限5验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps(dict(exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), checks=count), ensure_ascii=False))


if __name__ == "__main__":
    main()
