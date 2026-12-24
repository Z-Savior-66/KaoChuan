"""Verify independently configured X/Y prediction and the native delivery."""
import hashlib
import json
from pathlib import Path
import re
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT

def read(p):return p.read_text(encoding='utf-8-sig')
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()

def main():
    prefix='ballistic-axes-';records=json.loads(read(OUT/(prefix+'checks.json')))
    assert len(records)==6 and all(r['exit_code']==0 for r in records)
    for r in records:assert sha(Path(r['log']))==r['sha256']
    controller=read(OUT/(prefix+'controller.log'))
    count=int(re.search(r'PASS ballistic: (\d+) checks',controller).group(1));assert count>=343525
    for phrase in ['PASS separate XY:','10800 exact prior-release','PASS 96 near/mid/far','PASS all 12 algorithm switches']:
        assert phrase in controller,phrase
    assert '1556 checks' in read(OUT/(prefix+'pid-ui.log'))
    assert 'Live ballistic telemetry reached StatsPage' in read(OUT/(prefix+'stats-ui.log'))
    assert 'all twelve world-perception' in read(OUT/(prefix+'world.log'))
    history=read(OUT/(prefix+'historical.log'))
    assert 'PID isolation: 290636 checks' in history and 'PID modes: 470187 checks' in history
    baseline=OUT/'ballistic-axes-reference';snapshot={k.replace('\\','/'):v for k,v in json.loads(read(baseline/'snapshot.json')).items()}
    for name,expected in snapshot.items():assert sha(baseline/Path(name).name)==expected
    assert sha(ROOT/'Apotheosis/src/control/recovered_pid.cpp')==snapshot['Apotheosis/src/control/recovered_pid.cpp']
    assert sha(ROOT/'Apotheosis/src/control/ballistic_velocity_observer.h')==snapshot['Apotheosis/src/control/ballistic_velocity_observer.h']
    native=json.loads(read(OUT/(prefix+'native-verification.json')))
    exe=ROOT/'Release/Apotheosis.exe'
    assert native['status']=='PASS' and native['mode']=='LOCAL_TEST_NO_LOGIN_NO_VMP'
    assert native['sha256']==sha(exe) and native['exit_code']==0 and native['no_vmp_sdk_import']
    assert sha(Path(native['ui_image']))==native['ui_sha256']
    assert 'Native local-test executable ready:' in read(OUT/(prefix+'native-build.log'))
    firmware=Path('D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex')
    assert sha(firmware)=='C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F'
    assert sha(ROOT/'Release/ApotheosisModelTool.exe')=='A1B536BC749BF716ABB979AAC2418B82C32E39302972C83D84EAFB173F01E970'
    sources=['src/control/recovered_pid.h','src/control/pid_parameters.h','src/control/ballistic_lead.h','src/control/ballistic_pid.h',
        'src/control/recovered_aim_controller.cpp','src/control/controller_contract.h','src/config/config.cpp',
        'src/runtime/aim_loop.cpp','src/runtime/aim_telemetry.h','qt_ui/widgets/AimControllerFile.h','qt_ui/widgets/BallisticControls.h',
        'qt_ui/pages/AimSettingsPage.cpp','qt_ui/pages/StatsPage.cpp','qt_ui/remote/LanTuningServer.cpp',
        'tests/latency_pipeline/ballistic_axes_check.h','tests/latency_pipeline/test_ballistic.cpp','tests/latency_pipeline/test_ui.cpp',
        'tests/latency_pipeline/run_ballistic_axes.py','tests/latency_pipeline/verify_ballistic_axes_native.py',
        'tests/latency_pipeline/finalize_ballistic_axes.py','docs/控制层调参手册.md']
    result=dict(date='2026-11-12',feature='Separate ballistic X/Y prediction settings',
        status='NATIVE_LOCAL_BUILD_AND_SOFTWARE_CHECKS_PASSED_GAME_PENDING',exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),
        native=native,checks=records,ballistic_checks=count,old_path_steps=10800,isolation_checks=290636,historical_pid_checks=470187,
        semantics=['Six desktop/LAN fields: X/Y strength, maximum forecast time and maximum screen offset.',
            'Y settings absent in old INI/JSON inherit that parameter bank\'s X values; subsequent values persist independently in all 12 banks.',
            'Each axis has an independent observation window and forecast time; changing one axis cannot alter the other axis\'s prediction state.',
            'Each axis may be disabled with zero strength/time/offset; Y firing weakening and axis masks retain priority.',
            'INI keys and JSON v4 gain additive Y fields; prior versions remain readable. Original X keys are retained.',
            'Same X/Y settings reproduce the preceding predictor; original PID equations and the velocity-fit helper remain unchanged.',
            'Continues the explicitly requested native/no-login delivery using build-vmp.ps1 -LocalTest.'],
        limitations=['No live game, USB or inference-model test; existing ballistic limitations and reported turning/mismatch cases remain.',
            'Focused Qt controls and actual StatsPage tested; full interactive aim-page/LAN session was not automated.',
            'Old motion_timing and janus_net_bridge failures were not rerun or hidden.'],
        cleanup='No second runtime environment. Temporary Qt fixtures self-clean. Previously rejected EXE/object cleanup was not retried.',
        baseline=dict(path=str(baseline),files=len(snapshot),sha256=sha(baseline/'snapshot.json')),
        firmware=dict(path=str(firmware),sha256=sha(firmware),changed=False),
        sources=[dict(path='Apotheosis/'+p,sha256=sha(ROOT/'Apotheosis'/p)) for p in sources],
        artifacts=[dict(path=str(OUT/(prefix+n)),sha256=sha(OUT/(prefix+n))) for n in ['controls.png','stats.png','trace.csv','native-build.log','native-verification.json']])
    (OUT/(prefix+'validation.json')).write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    index=OUT/'validation.json';previous=json.loads(read(index));updated=dict(result)
    updated['previous_validation']=previous.get('previous_validation',{}) if previous.get('feature')==result['feature'] else previous
    index.write_text(json.dumps(updated,ensure_ascii=False,indent=2),encoding='utf-8')
    report=f'''X/Y 独立预测设置验证（2026-11-12）
交付：{exe}
大小：{exe.stat().st_size} 字节
SHA256：{sha(exe)}
继续用户已授权的本地直接启动版本，不加VMP、无需登录。固定入口build-vmp.ps1 -LocalTest，只构建主目标、复用原缓存。
X/Y各自设置提前强度、最大预测时间、最大偏移；0只关闭本轴提前。X按画面宽、Y按画面高独立限幅。
观察窗口和预测时间各自计算；修改Y不会影响X的预测状态，修改X也不会影响Y。
旧配置缺少Y时，从对应参数组载入后的X值初始化；保存后两轴独立。默认/第二/开镜共12参数银行INI/JSON往返通过。
JSON v4扩展三个可选Y字段，保留旧版本和旧X键。无效Y的JSON导入原子拒绝；运行时校验范围。
桌面/LAN提供六项，统计页分别显示预测时间、偏移和触顶。轴屏蔽及开火Y弱化仍优先。
{count}专项断言通过，包括上一版同值预测精确对照、双向隔离、独立关闭/时间/偏移上限、旧配置迁移和Qt六字段。
旧0/1/2共10800步完整控制器对照、96理想反馈闭环、1556配置/UI、StatsPage、世界/12切换、290636隔离与470187历史断言通过。
原PID计算cpp和速度拟合观察器源码哈希保持；未改算法参数的整体调试系数，未重新宣称472场景实战收益。
实际EXE无登录进入主界面并正常退出、无VMP段/SDK导入通过；现有INI哈希保持，临时smoke配置自清。
没有实机游戏/USB或真实LAN会话验收；保留原弹道姿势/倍率/突发转向等局限，旧motion_timing/Janus网络失败未重测或掩盖。
Janus1.26和模型加密器哈希保持；未改独立启动器/加密器/服务器或部署、刷写固件。未重试此前被拒绝的EXE/对象清理。
入口run_ballistic_axes.py、verify_ballistic_axes_native.py、finalize_ballistic_axes.py；validation.json保留previous_validation。
'''
    (OUT/'XY独立预测设置验证.txt').write_text(report,encoding='utf-8')
    print(json.dumps(dict(exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),checks=count),ensure_ascii=False))

if __name__=='__main__':main()
