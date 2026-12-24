"""Verify continuous ballistic prediction, unchanged old paths and VMP delivery."""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from finalize_nov8_controls import ROOT, OUT, read, sha


def main():
    prefix = "ballistic-smoothing-"
    records = json.loads(read(OUT / (prefix + "checks.json")))
    assert len(records) == 6 and all(r["exit_code"] == 0 for r in records)
    for r in records:
        assert sha(Path(r["log"])) == r["sha256"]
    controller = read(OUT / (prefix + "controller.log"))
    count = int(re.search(r"PASS ballistic: (\d+) checks", controller).group(1))
    assert count > 202425
    for text in ["10800 exact prior-release", "PASS 96 near/mid/far", "PASS all 12 algorithm switches",
                 "PASS paired low-confidence/quantization/cropping", "PASS full controller gap output gates"]:
        assert text in controller, text
    assert controller.count("PAIR uncertain fps=") == 12
    assert controller.count("QUANTIZED fps=") == 4
    assert "1556 checks" in read(OUT / (prefix + "pid-ui.log"))
    assert "Live ballistic telemetry reached StatsPage" in read(OUT / (prefix + "stats-ui.log"))
    assert "all twelve world-perception" in read(OUT / (prefix + "world.log"))
    history = read(OUT / (prefix + "historical.log"))
    assert "PID isolation: 290636 checks" in history and "PID modes: 470187 checks" in history

    # Verify both the original three-controller source baseline and the exact
    # immediately preceding ballistic predictor used in paired reproduction.
    baseline = OUT / "ballistic-reference"
    original = json.loads(read(baseline / "snapshot.json"))
    for name, expected in original.items():
        text = read(baseline / name).replace("namespace ballistic_reference", "namespace control").replace("ballistic_reference::", "control::").replace("\r\n", "\n")
        variants = [text.encode(), text.replace("\n", "\r\n").encode()]
        variants += [b"\xef\xbb\xbf" + data for data in variants[:]]
        assert expected in [hashlib.sha256(data).hexdigest() for data in variants], name
    prior = OUT / "ballistic-smoothing-reference"
    snapshot = json.loads(read(prior / "snapshot.json"))
    for name, expected in snapshot.items():
        assert sha(prior / Path(name).name) == expected
    for name in ["target_velocity_observer.h", "manual_lead_motion.h", "follow_compensator.h", "recovered_pid.h", "recovered_pid.cpp"]:
        assert sha(ROOT / "Apotheosis/src/control" / name) == sha(prior / name), name
    paired = read(prior / "ballistic_lead.h").replace("class BallisticLead {", "class BallisticLeadBeforeSmoothing {").replace("*this=BallisticLead{}", "*this=BallisticLeadBeforeSmoothing{}")
    for name in ["recovered_pid.h", "target_velocity_observer.h", "manual_lead_motion.h"]:
        paired = paired.replace('"' + name + '"', '"control/' + name + '"')
    assert paired.replace("\r\n", "\n") == read(prior / "before_smoothing.h").replace("\r\n", "\n")

    exe = ROOT / "Release/Apotheosis.exe"
    vmp = ROOT / "build/local-release/vmp"
    state = json.loads(read(vmp / "state.json"))
    assert sha(exe) == state["protectedSha256"].upper()
    assert sha(vmp / "Apotheosis.unpacked.exe") == state["nativeSha256"].upper()
    assert state["nativeSha256"] != state["protectedSha256"]
    project = ROOT / "Apotheosis/client/launcher/protect/apotheosis.vmp"
    assert sha(project) == state["projectSha256"].upper() == "6CF4A97A18AFCF4FEAE1ABC6A8D5C02CDB64161D1A66068066439A8ACA484FF3"
    build = OUT / (prefix + "release-build.log")
    assert "VMP executable ready:" in read(build)
    data = exe.read_bytes()
    pe = struct.unpack_from("<I", data, 60)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    sections = [data[table + 40*i:table + 40*i + 8].split(b"\0")[0].decode("ascii", errors="replace") for i in range(struct.unpack_from("<H", data, pe + 6)[0])]
    assert any(s.startswith(".apth") for s in sections)
    firmware = Path("D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex")
    assert sha(firmware) == "C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F"
    assert sha(ROOT / "Release/ApotheosisModelTool.exe") == "A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    cleanup = json.loads(read(OUT / (prefix + "cleanup.json")))
    assert cleanup["status"] == "RETAINED_AUTOMATIC_APPROVAL_REJECTED" and cleanup["reason"] == "blocked by policy"
    assert cleanup["attempts"] == 1 and not cleanup["fallback_deletion_attempted"]
    assert len(cleanup["files"]) == 9
    for item in cleanup["files"]:
        path = Path(item["path"])
        assert path.is_relative_to(OUT / "ui") and path.stat().st_size == item["bytes"]
    assert not (OUT / "pid-isolation-objects").exists()

    sources = ["src/control/ballistic_lead.h", "src/control/ballistic_velocity_observer.h",
               "src/control/recovered_aim_controller.h", "src/control/recovered_aim_controller.cpp",
               "qt_ui/widgets/BallisticControls.h", "qt_ui/remote/LanTuningServer.cpp",
               "tests/latency_pipeline/ballistic_smoothing_check.h", "tests/latency_pipeline/test_ballistic.cpp",
               "tests/latency_pipeline/run_ballistic_smoothing.py", "tests/latency_pipeline/finalize_ballistic_smoothing.py",
               "docs/控制层调参手册.md"]
    artifacts = [OUT / (prefix + name) for name in ["controls.png", "stats.png", "trace.csv", "controller-initial.log", "window-initial-controller.log", "cleanup.json"]]
    result = dict(date="2026-11-12", feature="Continuous ballistic lead without confidence/stop/reversal clearing",
                  status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",
                  exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state,
                  pe_sections=sections, build_entry="build-vmp.ps1", build_log=dict(path=str(build), sha256=sha(build)),
                  checks=records, ballistic_checks=count, idealized_feedback_loops=96, old_comparison_steps=10800,
                  pid_ui_checks=1556, isolation_checks=290636, historical_pid_checks=470187,
                  original_baseline=dict(path=str(baseline), files=len(original), snapshot_sha256=sha(baseline / "snapshot.json")),
                  preceding_baseline=dict(path=str(prior), files=len(snapshot), snapshot_sha256=sha(prior / "snapshot.json")),
                  semantics=["Only algorithm 3 uses the new independent 120 ms position-fit observer; old PID equations and observer helpers unchanged",
                             "Uncertain motion no longer forces prediction time to zero; continuous velocity and symmetric 50 ms lead smoothing replace stop/reversal clearing",
                             "Same-target cropped boxes keep the last complete scale, explicitly marked uncertain; no guessed scale before a valid sample",
                             "Brief same-target gaps output nothing, retain forecast/follow history up to 120 ms and accumulate successful camera motion; lost selection/change/deactivation still clear",
                             "Ballistic follow compensation learns/unwinds without hard clearing on maneuver; original shared FollowCompensator remains byte-identical",
                             "P/FF/follow remain adjustable and existing values preserved; I/D stay fixed zero; three ballistic controls and caps unchanged"],
                  limitations=["All motion, noise, pixel quantization and feedback trajectories here are synthetic; no real-game hit-rate or USB/capture latency claim",
                               "A retained cropped scale can be stale if actual range, pose or zoom changes; prolonged occlusion/identity changes still need real testing",
                               "No co-direction player-motion or projectile-drop implementation; no per-weapon or world-model dependency",
                               "Full authenticated aim settings and live LAN session not exercised; focused Qt controls and StatsPage rendered and checked",
                               "Historical motion_timing and janus_net_bridge failures were not rerun or hidden"],
                  iteration_evidence="Initial pixel-quantization regression and asymmetric-noise bias are retained in separate logs; final assertions kept unchanged and pass",
                  cleanup=cleanup,
                  firmware=dict(path=str(firmware), sha256=sha(firmware), changed=False, rebuild_required=False),
                  artifacts=[dict(path=str(p), sha256=sha(p)) for p in artifacts],
                  sources=[dict(path="Apotheosis/" + p, sha256=sha(ROOT / "Apotheosis" / p)) for p in sources])
    (OUT / (prefix + "validation.json")).write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    index = OUT / "validation.json"
    previous = json.loads(read(index))
    result["previous_validation"] = previous.get("previous_validation", {}) if previous.get("feature") == result["feature"] else previous
    index.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    report = f"""弹道提前量平滑与回拉修正验证（2026-11-12）
主程序：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
仅修改新 ID3 弹道观测 PID；旧经典/观测/兼容控制路径、I/D 固定0规则及已保存参数保持。
取消运动低可信100ms、无效框高150ms后预测置零、急停/转向清零和强制经过中心的路径。
新独立速度观察约120ms位置拟合，按噪声平滑；弹道偏移连续对称50ms平滑。上述是滤波常数，不是实体端到端响应实测。
裁切时沿用同目标最后完整尺度并显示状态。短暂缺帧不输出，保留不超过120ms的提前/跟随历史并补齐已发送运动；失选确认、换靶、停用仍清理。
P负责纠偏、FF负责移动速度、提前强度负责预测距离；时间/画面偏移是上限。跟随补偿独立学习残差，I=0不禁用它。桌面说明与LAN上限标签已更新。
{count}项专项检查通过，含12组修改前源码配对、4种帧率像素量化、远近/高速/裁切/停走/反向/缺帧与96组P/FF/跟随理想反馈闭环。
10800步原ID0/1/2控制器逐项对照、12种算法切换、1556项UI/配置、StatsPage、世界逻辑/12切换、290636隔离与470187历史PID断言通过。
原33份控制源码基线及本轮10份修改前源码哈希通过；原PID、旧观察器、ManualLeadMotion和FollowCompensator源码未变。
初次像素量化失败、非对称滤波造成噪声偏大的失败日志保留；未放宽原断言，修改后通过。
固定入口VMP构建、原生/保护/原项目哈希及.apth校验通过。Janus1.26及模型加密器哈希未变，无固件更新或刷写。
未修改冻结授权/启动器/加密器/服务器，未部署。专项EXE及8个对象的逐文件清理被自动审批以blocked by policy拒绝，保留在原缓存，未尝试其它删除方式；历史回归临时产物已由原入口清理，旧验收及基线保留。
这些是软件模拟和页面检查，不是用户现场根因确认或游戏命中实测；持续姿势、裁切、遮挡、倍率变化仍可能使尺度估计失准。同向移动与子弹下坠未实现。
旧motion_timing、janus_net_bridge失败未重测或掩盖。validation.json保留previous_validation。
入口tests/latency_pipeline/run_ballistic_smoothing.py、finalize_ballistic_smoothing.py。
证据ballistic-smoothing-validation.json、ballistic-smoothing-*.log、页面图和逐帧CSV。
"""
    (OUT / "弹道提前量平滑与回拉修正验证.txt").write_text(report, encoding="utf-8")
    print(json.dumps(dict(exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), checks=count), ensure_ascii=False))


if __name__ == "__main__":
    main()
