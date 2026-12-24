"""Record the user-requested native delivery and its reproducible evidence."""
import hashlib
import json
from pathlib import Path
import re
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT


def read(path):return path.read_text(encoding='utf-8-sig')
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def verify_reference(directory,namespace):
    snapshot=json.loads(read(directory/'snapshot.json'))
    for name,expected in snapshot.items():
        # The Windows snapshot writer preserved CRLF and translated LF again.
        # Undo that exact transport transformation before checking original bytes.
        text=(directory/name).read_bytes().decode('utf-8-sig').replace('\r\r\n','\n').replace('\r\n','\n')
        text=text.replace('namespace '+namespace,'namespace control').replace(namespace+'::','control::')
        variants=[text.encode(),text.replace('\n','\r\n').encode()]
        variants += [b'\xef\xbb\xbf'+v for v in variants[:]]
        assert expected.upper() in [hashlib.sha256(v).hexdigest().upper() for v in variants],name
    return snapshot


def main():
    prefix='ballistic-stability-';root=OUT/'ballistic-stability'
    checks=json.loads(read(OUT/(prefix+'checks.json')))
    assert len(checks)==8 and all(r['exit_code']==0 for r in checks)
    for r in checks:assert sha(Path(r['log']))==r['sha256']
    controller=read(OUT/(prefix+'controller.log'))
    count=int(re.search(r'PASS ballistic: (\d+) checks',controller).group(1));assert count>=287564
    for item in ['10800 exact prior-release','PASS 96 near/mid/far','PASS all 12 algorithm switches','PASS ballistic XY:',
                 'PASS full controller gap output gates']:assert item in controller,item
    assert '1556 checks' in read(OUT/(prefix+'pid-ui.log'))
    assert 'Live ballistic telemetry reached StatsPage' in read(OUT/(prefix+'stats-ui.log'))
    assert 'PASS 472 paired cases summarized' in read(OUT/(prefix+'analysis.log'))
    assert 'all twelve world-perception' in read(OUT/(prefix+'world.log'))
    history=read(OUT/(prefix+'historical.log'))
    assert 'PID isolation: 290636 checks' in history and 'PID modes: 470187 checks' in history
    original=verify_reference(OUT/'ballistic-reference','ballistic_reference')
    previous=verify_reference(root/'reference','ballistic_stability_reference')
    for name in ['recovered_pid.h','recovered_pid.cpp','target_velocity_observer.h','manual_lead_motion.h','follow_compensator.h']:
        assert sha(ROOT/'Apotheosis/src/control'/name)==previous[name].upper(),name
    analysis=json.loads(read(root/'analysis.json'))
    assert analysis['paired_cases']==472 and analysis['training_old_baseline_exact']
    native=json.loads(read(OUT/(prefix+'native-verification.json')))
    exe=ROOT/'Release/Apotheosis.exe'
    assert native['status']=='PASS' and native['sha256']==sha(exe) and native['exit_code']==0
    assert native['mode']=='LOCAL_TEST_NO_LOGIN_NO_VMP' and native['no_vmp_sdk_import']
    assert sha(Path(native['ui_image']))==native['ui_sha256']
    assert 'Native local-test executable ready:' in read(OUT/(prefix+'native-build.log'))
    firmware=Path('D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex')
    assert sha(firmware)=='C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F'
    assert sha(ROOT/'Release/ApotheosisModelTool.exe')=='A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970'
    project=ROOT/'Apotheosis/client/launcher/protect/apotheosis.vmp'
    assert sha(project)=='6CF4A97A18AFCF4FEAE1ABC6A8D5C02CDB64161D1A66068066439A8ACA484FF3'
    sources=['src/control/ballistic_tuning.h','src/control/ballistic_pid.h','src/control/ballistic_follow.h',
        'src/control/ballistic_velocity_observer.h','src/control/ballistic_lead.h','src/control/recovered_aim_controller.h',
        'src/control/recovered_aim_controller.cpp','src/control/controller_contract.h','src/runtime/aim_loop.cpp',
        'src/runtime/aim_telemetry.h','qt_ui/widgets/BallisticControls.h','qt_ui/pages/StatsPage.cpp',
        'qt_ui/remote/LanTuningServer.cpp','src/Apotheosis.cpp','src/license/LicenseGate.cpp','CMakeLists.txt',
        'tests/latency_pipeline/ballistic_stability_bench.cpp','tests/latency_pipeline/ballistic_xy_check.h',
        'tests/latency_pipeline/run_ballistic_stability.py','tests/latency_pipeline/analyze_ballistic_stability.py',
        'tests/latency_pipeline/verify_ballistic_native.py','tests/latency_pipeline/finalize_ballistic_stability.py',
        'tests/latency_pipeline/test_ballistic.cpp','tests/latency_pipeline/test_ui.cpp','tests/latency_pipeline/CMakeLists.txt',
        'tests/latency_pipeline/ballistic_smoothing_check.h',
        'docs/控制层调参手册.md']
    artifacts=[root/'final/summary.csv',root/'analysis.json',root/'tuning-history.csv',root/'comparison.png',
        root/'video-metadata.json',OUT/(prefix+'native-main.png'),OUT/(prefix+'controls.png'),OUT/(prefix+'stats.png'),
        OUT/(prefix+'native-build.log'),OUT/(prefix+'native-verification.json'),OUT/(prefix+'controller-first.log'),
        OUT/(prefix+'controller-window270.log'),OUT/(prefix+'native-build-initial.log')]
    result=dict(date='2026-11-12',feature='Ballistic XY stability and explicitly requested native local startup',
        status='NATIVE_LOCAL_BUILD_SOFTWARE_CHECKS_PASSED_REAL_GAME_PENDING',exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),
        build_entry='powershell -NoProfile -ExecutionPolicy Bypass -File .\\build-vmp.ps1 -LocalTest',
        user_override='This delivery explicitly requires no VMP and direct startup without login; default protected build still restores APOTH_LOCAL_TEST=OFF.',
        native=native,checks=checks,ballistic_checks=count,paired_cases=472,old_comparison_steps=10800,
        isolation_checks=290636,historical_pid_checks=470187,pid_ui_checks=1556,analysis=analysis,
        original_reference_files=len(original),preceding_reference_files=len(previous),
        semantics=['ID 3 alone: normalized height-clock velocity estimation, adaptive 120–240 ms observation window, continuous symmetric X/Y lead.',
            'Independent P+FF actuator keeps I/D at zero, caps proportional authority without moving geometric deadzones, caps FF at one measured velocity.',
            'Independent follow wrapper avoids learning acquisition/rapid-change transients; sustained residual learning remains enabled.',
            'X/Y share strength and forecast time; independent width/height caps, masks, Y firing weakening and macro prediction deduplication.',
            'Original ID 0/1/2 complete-path outputs remain identical to saved source; no existing tuning values overwritten.',
            'Local main starts without session adoption, startup verification or periodic authorization; no-model UI startup is supported.',
            'APOM key requests return locally without a network call; normal ONNX/engine required for offline inference.'],
        limitations=analysis['limitations']+['Some turning cases regress and 3 training scenarios contain 6 lost frames; these are reported, not hidden.',
            'Native GUI startup and focused Qt controls tested; no actual inference model, device, USB/game or live LAN session acceptance.',
            'Existing motion_timing and janus_net_bridge failures were not rerun or concealed.'],
        cleanup='Requested reproducible bench remains in the existing incremental test cache without a second DLL environment. Previously rejected ballistic EXE/8-object deletions were not retried. Temporary Qt configs self-clean; an initial smoke-generated default config is retained only in the evidence folder.',
        firmware=dict(path=str(firmware),sha256=sha(firmware),changed=False),
        sources=[dict(path='Apotheosis/'+p,sha256=sha(ROOT/'Apotheosis'/p)) for p in sources]+
                [dict(path=p,sha256=sha(ROOT/p)) for p in ['build-vmp.ps1','tools/build-native-test.ps1']],
        artifacts=[dict(path=str(p),sha256=sha(p)) for p in artifacts])
    (OUT/(prefix+'validation.json')).write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    index=OUT/'validation.json';older=json.loads(read(index))
    indexed=dict(result);indexed['previous_validation']=older.get('previous_validation',{}) if older.get('feature')==result['feature'] else older
    index.write_text(json.dumps(indexed,ensure_ascii=False,indent=2),encoding='utf-8')
    old=analysis['selected']['75']['previous'];new=analysis['selected']['75']['current']
    report=f'''弹道观测 PID 稳定性、X/Y 提前与本地直接启动验证（2026-11-12）

交付：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
按本轮用户明确要求：不加 VMP、不需要启动器登录；使用本地主程序原运行目录。
本轮固定入口增加 -LocalTest，仍只构建 Apotheosis、复用原增量缓存；普通入口恢复在线/VMP构建。
实际 EXE 无 VMP 段/SDK导入，主界面无会话直接启动、渲染、退出检查通过。现有 INI 哈希未变。
普通 ONNX/engine 可用于离线推理；加密 APOM 仍需内容密钥，本地构建不请求服务器。

仅新 ID3：联合框高积分/运动观察，120–240ms 拟合；噪声变化150ms、明确变化25ms、最终提前50ms平滑。
新独立 P+FF 输出器 I/D=0；P限响应不改死区，FF最多补足观测速度，跟随补偿暂缓学习追赶暂态。
X/Y 共用强度和时间、各自平滑；X按画面宽、Y按画面高限幅。屏蔽轴、开火Y弱化和宏X/Y去重通过。
原 PID 源文件和旧观察/跟随辅助哈希不变；旧0/1/2共10800步完整控制器精确对照通过，用户参数未覆写。

{count}专项断言、1556配置/UI、真实StatsPage、世界逻辑与12切换、290636隔离及470187历史PID断言通过。
472组修改前后合成闭环：标定10ms、长飞行1秒，近中远、噪声、不同FPS/死区/P/FF/跟随、实际延迟和标定错配。
远距匀速位置+框高噪声示例：提前标准差 {float(old['lead_std']):.3f}→{float(new['lead_std']):.3f}px；未来落点误差RMS {float(old['rms']):.3f}→{float(new['rms']):.3f}px。
该示例及汇总均是模型内数值，不是视频实测、实体时延或游戏命中率。用户视频没有内部检测/控制轨迹，未确认现场唯一根因。
364训练场景：旧39个失选场景/37499帧，新3个/6帧；额外X/Y各54组无失选。部分长飞行转向误差高于旧版，全部保留于analysis.json。
额外验证并非纯盲测：恢复短扰动响应要求后重新跑过。没有“所有场景最强”或实战命中保证。
最初长窗口造成250ms恢复回归失败，保留日志；缩短窗口/噪声平滑后原断言通过，未放宽旧数值断言。

视频接触图、各候选参数结果、逐帧轨迹、合成对比图和完整退步/失选表均在 ballistic-stability/。
启动器/模型加密器/服务器、原VMP项目、Janus1.26保持；无固件刷写或部署。旧motion_timing/Janus网络测试失败未重测或掩盖。
保留用户要求的测试台在原缓存；此前被自动审批拒绝的旧EXE/对象清理未重试，不新增运行环境。
入口：run_ballistic_stability.py、analyze_ballistic_stability.py、verify_ballistic_native.py、finalize_ballistic_stability.py。
validation.json 保留 previous_validation 历史。
'''
    (OUT/'弹道XY稳定性与本地测试验证.txt').write_text(report,encoding='utf-8')
    print(json.dumps(dict(exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),checks=count,cases=472),ensure_ascii=False))


if __name__=='__main__':main()
