"""Verify the authenticated protected release and retain all trial limitations."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment
from verify_ballistic_trial_protected import pe_info
WORK=OUT/"observed-prediction"
def read(path):return json.loads(path.read_text(encoding="utf-8-sig"))
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()
def main():
    before=read(WORK/"protected-before.json")
    for name,value in before["frozen_files"].items():assert sha(ROOT/name)==value,name
    for name,value in before["ini"].items():assert sha(ROOT/name)==value,name
    sources=read(WORK/"software-source-hashes.json")
    for name,value in sources.items():assert sha(ROOT/name)==value,name
    original=read(WORK/"before.json")
    for name in ("recovered_pid.cpp","target_velocity_observer.h","manual_lead_motion.h","manual_lead_transition.h","follow_compensator.h"):
        relative=str(Path("Apotheosis/src/control")/name)
        assert sha(ROOT/relative)==original[relative].upper(),relative
    checks=read(WORK/"software-checks.json")
    assert all(item["exit_code"]==0 for item in checks)
    cache=(ROOT/"build/local-release/CMakeCache.txt").read_text(encoding="utf-8-sig")
    assert "APOTH_LOCAL_TEST:BOOL=OFF" in cache and "APOTH_WITH_VMP:BOOL=ON" in cache
    auth={}
    for line in cache.splitlines():
        if ":" in line and "=" in line:
            key=line.split(":",1)[0]
            if key in before["cached_auth_value_hashes"]:auth[key]=hashlib.sha256(line.split("=",1)[1].encode()).hexdigest().upper()
    assert auth==before["cached_auth_value_hashes"]
    exe=ROOT/"Release/Apotheosis.exe";native=ROOT/"build/local-release/vmp/Apotheosis.unpacked.exe"
    state=read(ROOT/"build/local-release/vmp/state.json")
    assert sha(exe)==state["protectedSha256"].upper()
    assert sha(native)==state["nativeSha256"].upper()!=sha(exe)
    assert sha(ROOT/"Apotheosis/client/launcher/protect/apotheosis.vmp")==state["projectSha256"].upper()=="6CF4A97A18AFCF4FEAE1ABC6A8D5C02CDB64161D1A66068066439A8ACA484FF3"
    assert sha(Path("D:/Kaochuan/VMProtectSDK/VMProtect_Con.exe"))==state["consoleSha256"].upper()
    sections,imports=pe_info(exe)
    assert any(s.startswith(".apth") for s in sections)
    assert not any(s.lower().startswith("vmprotectsdk") for s in imports)
    assert b"[LICENSE] Heartbeat verified" in native.read_bytes()
    assert b"[LOCAL_SMOKE]" not in native.read_bytes()
    assert "VMP executable ready:" in (WORK/"protected-build.log").read_text(encoding="utf-8",errors="replace")
    firmware=Path("D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex")
    assert sha(firmware)=="C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F"
    assert sha(ROOT/"Release/ApotheosisModelTool.exe")=="A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970"
    assert not any(p.is_file() and p.suffix.lower() in {".onnx",".engine",".keyexp"} for p in (ROOT/"Release/models/decrypted").glob("*"))
    unexpected=WORK/"unexpected-local.png";assert not unexpected.exists()
    env=environment();env.pop("APOTHEOSIS_AUTOSTART_TRT",None)
    with (WORK/"denied.log").open("wb") as log:
        p=subprocess.Popen([str(exe),"--session-handle","0","--local-smoke",str(unexpected)],cwd=ROOT/"Release",env=env,stdout=log,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
        try:code=p.wait(timeout=30)
        except subprocess.TimeoutExpired:p.terminate();p.wait(timeout=5);raise
    assert code==0 and not unexpected.exists()
    analysis=read(WORK/"analysis.json")
    result=dict(date="2026-11-14",feature="Observed PID prediction and manual magnification selection",
        status="SOFTWARE_CHECKS_PROTECTED_BUILD_AND_INVALID_SESSION_GATE_VERIFIED_LIVE_TRIAL_PENDING",
        exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),vmp_state=state,sections=sections,imports=imports,
        source_hashes=sources,software_checks=checks,functional_assertions=243855,baseline_full_control_steps=13500,
        historical_isolation_assertions=290636,historical_pid_assertions=470187,pid_ui_assertions=1556,
        trial_analysis=str(WORK/"analysis.json"),trial_analysis_sha256=sha(WORK/"analysis.json"),
        tuned_pairs=334,additional_pairs=44,all_passed_scenarios=False,
        protected_gate=dict(invalid_session_rejected=True,local_smoke_inactive=True,exit_code=code),
        frozen_files_verified=len(before["frozen_files"]),existing_ini_unchanged=True,cached_auth_values_unchanged=True,
        build_entry="build-vmp.ps1",host_shim=str(OUT/"ballistic-axes-protected-host.ps1"),
        build_log_sha256=sha(WORK/"protected-build.log"),
        unchanged_control_sources=["recovered_pid.cpp","target_velocity_observer.h","manual_lead_motion.h","manual_lead_transition.h","follow_compensator.h"],
        firmware_unchanged=True,modeltool_unchanged=True,
        limits=analysis["important_limits"]+["Known pre-existing motion_timing and Janus Raw-frame failures were not rerun or hidden.",
            "No launcher/modeltool/server changes, deployment or firmware flashing.",
            "Previously rejected cleanup was not retried; existing caches and helper artifacts retained."])
    (WORK/"validation.json").write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding="utf-8")
    index=OUT/"validation.json";previous=read(index);indexed=dict(result)
    indexed["previous_validation"]=previous.get("previous_validation",{}) if previous.get("feature")==result["feature"] else previous
    index.write_text(json.dumps(indexed,ensure_ascii=False,indent=2),encoding="utf-8")
    example=analysis["example"]
    text=f"""观测 PID 预测设置试用版交付验证（2026-11-14）
成品：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}

入口：现有启动器登录启动。沿用 build-vmp.ps1、原 VMP 工程和唯一增量缓存。
APOTH_LOCAL_TEST=OFF，APOTH_WITH_VMP=ON；原生/保护/工具/工程哈希、.apth段、
无 VMProtectSDK DLL 依赖检查通过。实际保护 EXE 拒绝空会话，本地免登录 smoke 无效。
未使用有效账号完成在线登录、加密模型、推理模型、真实 USB 或游戏验收。

使用：控制 → 预测设置，选择热键组和默认/第二/开镜参数档；
若该档目前不是观测 PID，点击“使用观测 PID”后使用新预测。
F1/F2/F3/F4/F6/F8 分别选择 1/2/3/4/6/8 倍，重复按不关闭，松开保持。
每倍率 X/Y 提前量独立，范围 0～5，步进 0.005。Y 默认关闭。
预判平滑和变向响应主要调节强度大于 1 的额外趋势分量。
旧配置缺少新字段时，六倍率 X 沿用该档原提前量，Y=0，不改写用户已有配置。

算法：仍使用原观测 PID，P/FF/跟随公式与原速度观察器源码保持。
预测只形成瞄点偏移；强度 0～1 的默认兼容路径保持原行为。
大于 1 使用“原强度1即时分量＋(强度-1)×稳定趋势分量”。
额外趋势独立维护 60/120/200ms 位置拟合，累计图像对齐的成功鼠标反馈，
依据新帧创新误差、拟合噪声与速度不确定度分配权重。
存在相机运动变化和显著的模型速度分歧时，连续过渡到原相同强度的响应，
不把它表述为已经识别真实鼠标延迟；偏移不会因该保护直接乘到零。
二次趋势候选在闭环中退步，已撤回；最终没有加速度×长飞行时间平方外推。
独立图像时间推进；重复图像不增加趋势证据。同身份短缺帧最多120ms续接，
缺帧不输出；真换目标/类别/部位、超时、停用及异常输入清理状态。
F键切倍率只改变预测参数，不重置原跟踪/PID/FF。显式倍率预测与宏对应轴预测去重。
开镜触发依据右键/LT按住或程序自动开镜控制状态，不是实际游戏倍率/ADS图像识别。

可选远近调整默认不减量；按当前倍率的近/远框高占比参考收小近处，
不依赖世界模型，不输出真实米数，也不隐式增加远处强度。
参考尺寸未设置时不做远近修正；参考需保持类别、部位、姿态和倍率一致。
裁切、姿态和类别变化仍可能使尺寸近似失准；不是通用实测弹道。
原半框强度映射的稳态含义保留，长达1秒的飞行仍可能提前不足。

验证：243855项新功能/配置/Qt页面/LAN真实回环断言，
13500步修改前完整控制输出对照（观测≤1及原0/2/3）；
1556配置/UI，真实StatsPage，世界逻辑与12链切换，
290636隔离及470187历史PID断言通过，未放宽历史数值断言。
LAN通过实际本地HTTP读写、三档六倍率XY字段、保存重开和非法批次原子拒绝。
页面交互测试隔离了发布/配置管理边界，未宣称真实远程LAN或硬件会话验收。

完成334组开发期配对闭环及选定后追加44组；均为软件合成，不是全部场景通过。
主组225组合无失选，平均未来落点RMS约4.929→4.909px；
延迟/增益压力组仍有失选，旧7120帧、新6061帧，完整退步记录见analysis.json。
示例{example['case']}：提前标准差{float(example['old']['lead_std']):.3f}→{float(example['new']['lead_std']):.3f}px，
未来落点RMS{float(example['old']['rms']):.3f}→{float(example['new']['rms']):.3f}px。
水平玩家运动组8组合无失选，平均RMS约9.691→9.624px，但有个别退步；
未测量真实角色横移速度，未解决子弹速度继承的不确定性，不保证A/D实战命中。
Y新增功能与旧版无Y提前量的结果不能当成等强度滤波性能对比。
追加44组无失选，但8组RMS增加超过0.1px；它们未用于之后调参。
失败候选和最初编译/配置回读失败记录保留，未挑选正面结果宣称全面更好。

52份冻结文件、现有INI及缓存授权值哈希保持。Janus1.26、模型加密器保持；
未改/构建启动器、加密器、服务器，未部署、刷写或重试已拒绝清理。
旧 motion_timing 和 Janus Raw 帧失败未重测或掩盖。
证据：observed-prediction/validation.json、analysis.json、comparison.png、
software-checks.json、protected-build.log、denied.log、final/与additional/逐帧CSV。
"""
    (OUT/"观测PID预测设置试用版交付验证.txt").write_text(text,encoding="utf-8")
    print(json.dumps(dict(exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),protected_gate="PASS"),ensure_ascii=False))
if __name__=="__main__":main()
