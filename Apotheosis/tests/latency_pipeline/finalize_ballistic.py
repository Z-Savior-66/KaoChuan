"""Verify the independent ballistic release, baseline identity and retained history."""
import hashlib
import json
from pathlib import Path
import re
import struct
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from finalize_nov8_controls import ROOT,OUT,read,sha


def main():
    records=json.loads(read(OUT/"ballistic-checks.json"))
    assert len(records)==6 and all(r["exit_code"]==0 for r in records)
    for r in records:assert sha(Path(r["log"]))==r["sha256"]
    control=read(OUT/"ballistic-controller.log")
    count=int(re.search(r"PASS ballistic: (\d+) checks",control).group(1))
    assert count==196775 and "10800 exact prior-release" in control
    assert "1556 checks" in read(OUT/"ballistic-pid-ui.log")
    assert "Live ballistic telemetry reached StatsPage" in read(OUT/"ballistic-stats-ui.log")
    assert "all twelve world-perception" in read(OUT/"ballistic-world.log")
    history=read(OUT/"ballistic-historical.log")
    assert "PID isolation: 290636 checks" in history and "PID modes: 470187 checks" in history
    baseline=OUT/"ballistic-reference"
    snapshot=json.loads(read(baseline/"snapshot.json"))
    for name,expected in snapshot.items():
        text=read(baseline/name).replace("namespace ballistic_reference","namespace control").replace("ballistic_reference::","control::").replace("\r\n","\n")
        variants=[text.encode(),text.replace("\n","\r\n").encode()]
        variants += [b"\xef\xbb\xbf"+x for x in variants[:]]
        assert expected in [hashlib.sha256(x).hexdigest() for x in variants],name
    exe=ROOT/"Release/Apotheosis.exe";vmp=ROOT/"build/local-release/vmp"
    state=json.loads(read(vmp/"state.json"))
    assert sha(exe)==state["protectedSha256"].upper()
    assert sha(vmp/"Apotheosis.unpacked.exe")==state["nativeSha256"].upper()
    assert state["nativeSha256"]!=state["protectedSha256"]
    assert sha(ROOT/"Apotheosis/client/launcher/protect/apotheosis.vmp")==state["projectSha256"].upper()
    build=OUT/"ballistic-release-build.log";assert "VMP executable ready:" in read(build)
    data=exe.read_bytes();pe=struct.unpack_from("<I",data,60)[0]
    table=pe+24+struct.unpack_from("<H",data,pe+20)[0]
    sections=[data[table+40*i:table+40*i+8].split(b"\0")[0].decode("ascii",errors="replace") for i in range(struct.unpack_from("<H",data,pe+6)[0])]
    assert any(s.startswith(".apth") for s in sections)
    firmware=Path("D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex")
    assert sha(firmware)=="C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F"
    assert sha(ROOT/"Release/ApotheosisModelTool.exe")=="A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    assert not (OUT/"ui/ballistic_check.exe").exists()
    assert not list((OUT/"ui/CMakeFiles/ballistic_check.dir").rglob("*.obj"))
    assert not (OUT/"pid-isolation-objects").exists()
    sources=["src/control/ballistic_lead.h","src/control/recovered_pid.h","src/control/recovered_pid.cpp",
             "src/control/recovered_aim_controller.h","src/control/recovered_aim_controller.cpp","src/control/controller_contract.h",
             "src/control/pid_parameters.h","src/config/config.h","src/config/config.cpp",
             "src/runtime/pid_runtime_state.h","src/runtime/world_state.cpp","src/runtime/aim_loop.cpp","src/runtime/aim_telemetry.h",
             "qt_ui/widgets/BallisticControls.h","qt_ui/widgets/PidAlgorithmSelector.h","qt_ui/widgets/AimControllerFile.h",
             "qt_ui/pages/AimSettingsPage.cpp","qt_ui/pages/StatsPage.cpp","qt_ui/remote/LanTuningServer.cpp",
             "tests/latency_pipeline/CMakeLists.txt","tests/latency_pipeline/test_ballistic.cpp","tests/latency_pipeline/test_pid_ui.cpp",
             "tests/latency_pipeline/test_ui.cpp","tests/controller_dynamics/test_pid_modes.cpp","tests/world_model_tests/test_logic.cpp",
             "tests/latency_pipeline/run_ballistic.py","tests/latency_pipeline/finalize_ballistic.py","docs/控制层调参手册.md"]
    result=dict(date="2026-11-12",feature="Independent universal ballistic observed controller with forced zero I/D",
        status="PROTECTED_BUILD_AND_SOFTWARE_CHECKS_PASSED_HARDWARE_PENDING",exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),
        build_state=state,pe_sections=sections,build_entry="build-vmp.ps1",build_log=dict(path=str(build),sha256=sha(build)),
        checks=records,ballistic_checks=count,pid_ui_checks=1556,isolation_checks=290636,historical_pid_checks=470187,
        baseline=dict(path=str(baseline),files=len(snapshot),snapshot_sha256=sha(baseline/"snapshot.json"),comparison_steps=10800,algorithms=[0,1,2],lead_values=[0,1,5]),
        semantics=["New algorithm ID 3 owns full tracker, target selection, observer, forecast, PID, compensation and path/feedback/world state",
                   "Forecast seconds = .020 * strength / filtered normalized box height; bounded by configurable time and frame-width offset, never half-box width",
                   "No world model or per-weapon inputs; defaults strength 1, max 750 ms, max 50% frame width are heuristic trial values",
                   "I/D forced to zero on both axes in runtime and parameter storage; desktop and LAN omit the controls only for ID 3",
                   "New horizontal forecast replaces fixed and macro horizontal lead; original observed and classic-test calculations remain unchanged",
                   "Prior classic-test ID 2 is the primary Classic label; old ID 0 values retained under legacy compatibility, migration promotes saved test values",
                   "INI marker and JSON v4 preserve 12 independent parameter sets; old JSON v1/v2/v3 migrate without overwriting old 0/1/2 banks"],
        limits=["Not tested on actual game, USB or hardware; no claimed accuracy/latency gain",
                "Box size is an approximate distance cue; sustained pose changes, partial visibility and zoom cannot be perfectly distinguished",
                "No projectile drop or player co-direction compensation in this change",
                "Historical motion_timing and janus_net_bridge failures were not rerun or hidden",
                "Focused Qt controls and live StatsPage tested; full authenticated AimSettingsPage and live LAN session not exercised"],
        fixture_update="Old invalid-algorithm test used ID 3; now uses ID 4. Initial failure log retained; no historical numeric parity expectations weakened",
        cleanup="New ballistic helper EXE and target objects removed; historical runner helpers and temporary Qt fixtures removed; original incremental caches preserved",
        firmware=dict(path=str(firmware),sha256=sha(firmware),changed=False,rebuild_required=False),
        sources=[dict(path="Apotheosis/"+p,sha256=sha(ROOT/"Apotheosis"/p)) for p in sources])
    (OUT/"ballistic-validation.json").write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding="utf-8")
    index=OUT/"validation.json";previous=json.loads(read(index))
    result["previous_validation"]=previous.get("previous_validation",{}) if previous.get("feature")==result["feature"] else previous
    index.write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding="utf-8")
    report=f"""独立弹道观测 PID 验证（2026-11-12）
主程序：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
新增 ID3 弹道观测 PID：框高占比与目标速度产生通用水平预测；无需世界模型或逐武器弹道表。同向移动与子弹下坠不在本次范围。
预测时间=0.020秒×强度÷稳定框高占比；默认强度1、时间上限750ms、偏移上限画面宽50%，均为试用起点，非游戏弹道实测。
不再用固定几个框宽限制新方案；最大预测时间和画面偏移独立限幅，性能统计页显示需求/实际/上限与触顶或低可信原因。
新方案仅 I/D 两轴强制为0，页面隐藏对应四项，旧算法的I/D与完整计算保持。新水平预测替代原固定和宏水平提前。
所有算法实例及跟踪、观察、补偿、世界记忆、反馈窗口、时钟、轨迹、世界感知缓存独立；12种切换检查通过。
196775项新算法/旧链逐步对照/独立性/配置/Qt检查通过，其中10800步与修改前精确源代码对照覆盖ID0/1/2、提前0/1/5及世界开关。
1556项PID界面组件/INI/JSON检查、真实StatsPage限幅展示、世界逻辑与12种感知切换、290636隔离与470187历史PID断言通过。
旧无效算法测试把3视为无效，随新增ID3改为4；初次失败记录在ballistic-historical-initial.log，未弱化数值对照。
正式经典入口为原测试版ID2；旧ID0兼容入口及参数保留。旧文件首次迁移选择已有测试版参数，缺少时从原值初始化；新弹道从观测参数初始化并清I/D。
INI带版本标记，JSON v4兼容v1/v2/v3，三档共12份独立参数。参数重开与错误导入原子性通过。
固定build-vmp.ps1及原VMP项目完成交付，原生/保护/项目哈希与.apth通过。Janus1.26及模型加密器哈希不变，无需固件更新。
新专项EXE和对象已清理，原增量缓存、基线与证据保留。未修改冻结授权/启动器/加密器/服务器，未部署。
未验收真实游戏、USB或手感；未实测完整授权瞄准页面或LAN会话。尺度近似对持续姿势/遮挡/倍率变化仍有限制，不宣称命中或延迟收益。
旧motion_timing和janus_net_bridge失败未重测或掩盖。validation.json保留previous_validation。
入口tests/latency_pipeline/run_ballistic.py、finalize_ballistic.py；证据ballistic-validation.json、ballistic-*.log、ballistic-controls.png、ballistic-stats.png。
"""
    (OUT/"独立弹道观测PID验证.txt").write_text(report,encoding="utf-8")
    print(json.dumps(dict(exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),checks=count),ensure_ascii=False))


if __name__=="__main__":main()
