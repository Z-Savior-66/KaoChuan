"""Verify range/sampling/retirement delivery without a real device or account."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment
from verify_ballistic_trial_protected import pe_info
WORK=OUT/"prediction-sampling"
def read(path):return json.loads(path.read_text(encoding="utf-8-sig"))
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()
def main():
    before=read(WORK/"protected-before.json")
    for name,digest in before["frozen_files"].items():assert sha(ROOT/name)==digest,name
    for name,digest in before["ini"].items():assert sha(ROOT/name)==digest,name
    sources=read(WORK/"source-hashes.json")
    for name,digest in sources.items():assert sha(ROOT/name)==digest,name
    checks=read(WORK/"software-checks.json")
    for c in checks:assert c["exit_code"]==0 and sha(Path(c["log"]))==c["sha256"],c["name"]
    prior=read(OUT/"observed-prediction/before.json")
    for name in ("recovered_pid.cpp","target_velocity_observer.h","manual_lead_motion.h","manual_lead_transition.h","follow_compensator.h"):
        key=str(Path("Apotheosis/src/control")/name);assert sha(ROOT/key)==prior[key].upper(),name
    history=(ROOT/"Apotheosis/tests/controller_dynamics/test_pid_modes.cpp").read_text(encoding="utf-8")
    assert (WORK/"retained_history.inc").read_text(encoding="utf-8")==history[:history.index("\nint main(){")]
    cache=(ROOT/"build/local-release/CMakeCache.txt").read_text(encoding="utf-8-sig")
    assert "APOTH_LOCAL_TEST:BOOL=OFF" in cache and "APOTH_WITH_VMP:BOOL=ON" in cache
    auth={}
    for line in cache.splitlines():
        if ":" in line and "=" in line:
            key=line.split(":",1)[0]
            if key in before["cached_auth_value_hashes"]:
                auth[key]=hashlib.sha256(line.split("=",1)[1].encode()).hexdigest().upper()
    assert auth==before["cached_auth_value_hashes"]
    state=read(ROOT/"build/local-release/vmp/state.json")
    exe=ROOT/"Release/Apotheosis.exe";native=ROOT/"build/local-release/vmp/Apotheosis.unpacked.exe"
    assert sha(exe)==state["protectedSha256"].upper()
    assert sha(native)==state["nativeSha256"].upper()!=sha(exe)
    assert sha(ROOT/"Apotheosis/client/launcher/protect/apotheosis.vmp")==state["projectSha256"].upper()=="6CF4A97A18AFCF4FEAE1ABC6A8D5C02CDB64161D1A66068066439A8ACA484FF3"
    assert sha(Path("D:/Kaochuan/VMProtectSDK/VMProtect_Con.exe"))==state["consoleSha256"].upper()
    sections,imports=pe_info(exe)
    assert any(s.startswith(".apth") for s in sections)
    assert not any(s.lower().startswith("vmprotectsdk") for s in imports)
    data=native.read_bytes();assert b"[LICENSE] Heartbeat verified" in data and b"[LOCAL_SMOKE]" not in data
    assert "VMP executable ready:" in (WORK/"protected-build.log").read_text(encoding="utf-8",errors="replace")
    assert sha(ROOT/"Release/ApotheosisModelTool.exe")=="A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    assert sha(Path("D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex"))=="C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F"
    assert not any(p.is_file() and p.suffix.lower() in {".onnx",".engine",".keyexp"} for p in (ROOT/"Release/models/decrypted").glob("*"))
    unexpected=WORK/"unexpected-local.png";assert not unexpected.exists()
    env=environment();env.pop("APOTHEOSIS_AUTOSTART_TRT",None)
    gate_checks=[]
    for attempt in range(10):
        gate_log=WORK/f"denied-final-{attempt}.log"
        with gate_log.open("wb") as log:
            process=subprocess.Popen([str(exe),"--session-handle","0","--local-smoke",str(unexpected)],cwd=ROOT/"Release",env=env,stdout=log,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
            try:code=process.wait(timeout=30)
            except subprocess.TimeoutExpired:process.terminate();process.wait(timeout=5);raise
        gate_check=dict(attempt=attempt,exit_code=code,smoke_image=unexpected.exists(),sha256=sha(exe))
        gate_checks.append(gate_check)
        (WORK/"gate-checks.json").write_text(json.dumps(gate_checks,indent=2),encoding="utf-8")
        assert code==0 and not unexpected.exists(),gate_check
    (WORK/"denied.log").write_bytes(gate_log.read_bytes())
    functional=(WORK/"functional.log").read_text(encoding="utf-8",errors="replace")
    assertions=int(re.search(r"PASS (\d+) range, retirement",functional).group(1))
    result=dict(date="2026-11-14",feature="Prediction strength 100, near/far sampling and two available PID modes",
        status="SOFTWARE_AND_PROTECTED_INVALID_SESSION_GATE_VERIFIED_LIVE_SESSION_PENDING",
        exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),vmp_state=state,sections=sections,imports=imports,
        source_hashes=sources,software_checks=checks,functional_assertions=assertions,
        supported_full_controller_baseline_steps=6300,historical_pid_steps=27000,historical_observed_steps=2400,
        retained_history_assertions=468600,selector_config_assertions=1549,
        old_strength_0_to_5_predictor_exact_comparison=True,range_100_full_controller=True,
        retired_modes=dict(selectable=[2,1],legacy_mapping={"0":2,"3":1},parameters_archived=True),
        sampler=dict(seconds=2,min_samples=8,min_coverage=.8,max_relative_iqr=.15,
            unique_captures=True,class_bound_references=True,
            no_world_model_required=True,failed_or_cancelled_samples_preserve_prior=True),
        protected_gate=dict(invalid_session_rejected=True,local_smoke_inactive=True,exit_code=code,consecutive_checks=gate_checks),
        earlier_protected_startup_failure=read(WORK/"startup-failure-investigation.json"),
        frozen_files_verified=len(before["frozen_files"]),existing_ini_unchanged=True,cached_auth_values_unchanged=True,
        build_entry="build-vmp.ps1",host_shim=str(OUT/"ballistic-axes-protected-host.ps1"),
        limitations=[
            "No actual model, game, USB, valid-account login or remote LAN session was tested.",
            "Strength 100 was tested for range, persistence, finite output and exceeding the previous bound, not live-game stability.",
            "Previous algorithm performance regressions and timing/inheritance limits remain; no new performance claim.",
            "Retired full-controller ID0/3 numerical paths are historical archives, not current selectable behavior; original numerical assertions were not weakened.",
            "Reference samples must be repeated after capture/model/pose changes; collection aborts on changes during the sampling session.",
            "UI publication boundaries were isolated in the harness; LAN transport used real local HTTP loopback.",
            "An earlier protected output intermittently exited 0x80000004. It and failed checks were preserved; the final output was relinked/reprotected with unchanged production sources and protection policy, and passed 10 consecutive gate checks. The earlier exception's cause remains unconfirmed.",
            "Known motion_timing/Janus Raw-frame failures were not rerun or hidden; previously rejected cleanup was not retried."],
        firmware_and_modeltool_unchanged=True,no_launcher_modeltool_server_build_or_deployment=True)
    (WORK/"validation.json").write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding="utf-8")
    index=OUT/"validation.json";previous=read(index);updated=dict(result)
    updated["previous_validation"]=previous.get("previous_validation",{}) if previous.get("feature")==result["feature"] else previous
    index.write_text(json.dumps(updated,ensure_ascii=False,indent=2),encoding="utf-8")
    report=f"""提前量100、近远取样与算法精简交付验证（2026-11-14）
成品：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}

经典PID提前量、观测预测页六倍率X/Y及对应运行时/INI/JSON/LAN范围统一扩展为0..100，
原数值不改写、步进0.005保留，100以上校验拒绝或运行时夹到100。
原0..5范围预测器与修改前源码逐步精确对照通过；未重调预测公式或P/FF。

近处/远处参考右侧各新增“取样（2秒）”。保持同倍率、同类别、完整中心目标，
松开瞄准热键后点击；两秒内至少8个独立图像样本、有效率80%、尺寸IQR/中位数≤15%。
用实际检测图像高度计算百分比，写入所选热键组/参数档/倍率，记录类别，
运行时不把该参考用于其它类别；手工编辑参考尺寸会解除对应端类别绑定。
重复/旧/低可信、裁切、中心多目标、类别漂移、框尺寸不稳等不形成有效参考。
近处必须大于远处；样本失败、取消或中途换倍率/配置/模型/尺寸/瞄准状态保留原值。
操作不启用世界模型，不写世界距离标定；近处减量0仍表示不减量。
模型、采集和姿态改变后需要重新取样，并未增加持久化模型指纹自动失效功能。

界面和LAN只保留经典PID(ID2)与观测PID(ID1)，运行入口也不再启用ID0/3分支。
旧经典0→已存经典2，弹道3→已存观测1，各参数档独立迁移，
原0/3数据仍作为INI/JSON兼容存档，不重新编号、不将弹道强度换算为观测强度。
目的参数缺失时沿用既有参数银行初始化规则，不伪造新的实测参数。

{assertions}项新专项通过：6300步剩余完整控制路径精确对照、
0..5预测器逐步对照、两轴100真实控制输出越过旧上限、
12银行/六倍率INI与JSON保存重开、实际Qt取样2秒/取消/失败/隔离、
运行时退役ID不能激活、旧配置迁移且原数据保留、剩余链冷切换、
真实本地HTTP高值写入/保存及非法批次原子拒绝。
1549配置/选择器检查，真实StatsPage和世界逻辑/感知缓存切换通过。
原历史源码的27000步PID算术及2400步观测完整控制原断言执行，计468600断言。
原退役0/3完整控制数值不再是当前语义，原断言和旧交付证据保留，未改弱数值断言。
首次两个测试构建失败与离屏字体缺失记录保留，最后用原应用字体和样式检查实际页面。
前一次保护成品启动偶发0x80000004，首次未记录具体退出码，第二次及六次重复中的一次已记录；失败二进制和日志保留。
生产源码、授权代码及保护工程未因该问题改动，固定入口重新链接和保护，最终成品连续10次空会话检查通过；此前异常根因未确认。

固定build-vmp.ps1、原保护工程及原local-release缓存，登录开启/VMP开启。
原生/保护/工程/工具哈希、.apth及无SDK DLL导入通过；实际空会话拒绝，
本地免登录smoke不可用。未使用有效账号验收在线登录，未做真实模型/USB/游戏取样。
52冻结文件、现有INI及缓存授权值哈希保持；Janus1.26/模型加密器保持，
未改/构建启动器、加密器、服务器，未部署、刷写或重试既有拒绝清理。
100只验证数值范围、有限输出和保存，不声称强度100实战稳定。
前版压力模拟的退步/失选、A/D与子弹速度继承限制仍然成立，本轮未重调或声称解决。
旧motion_timing与Janus Raw帧失败未重测或掩盖；validation.json保留previous_validation。

入口：run_prediction_sampling.py、verify_prediction_sampling.py。
证据：prediction-sampling/validation.json、software-checks.json、page.png、
before/、observed_prediction_before.h、protected-build.log、denied.log。
"""
    (OUT/"提前量100与近远取样交付验证.txt").write_text(report,encoding="utf-8")
    print(json.dumps(dict(exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),gate="PASS",checks=assertions),ensure_ascii=False))
if __name__=="__main__":main()
