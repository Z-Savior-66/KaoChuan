"""Validate the protected release and record independent PID chain ownership."""
from pathlib import Path
import hashlib
import json
import struct

root=Path(__file__).resolve().parents[3]
out=root/'build/local-release/pipeline-checks'
exe=root/'Release/Apotheosis.exe'
vmp=root/'build/local-release/vmp'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()
state=json.loads((vmp/'state.json').read_text(encoding='utf-8-sig'))
assert sha(exe)==state['protectedSha256'].upper()
assert sha(vmp/'Apotheosis.unpacked.exe')==state['nativeSha256'].upper()
assert state['nativeSha256']!=state['protectedSha256']
raw=exe.read_bytes();pe=struct.unpack_from('<I',raw,60)[0]
table=pe+24+struct.unpack_from('<H',raw,pe+20)[0]
sections=[raw[table+40*i:table+40*i+8].split(b'\0')[0].decode('ascii',errors='replace')
          for i in range(struct.unpack_from('<H',raw,pe+6)[0])]
assert any(s.startswith('.apth') for s in sections)
required={
 'pid-isolation.log':['PASS 14400 pre-split complete-controller steps','PASS all six algorithm transitions',
                      'PASS independent feedback/path state','PASS PID isolation: 290636 checks'],
 'pid-isolation-modes.log':['PASS 27000 historical PID steps','PASS 2400 full observed-controller steps',
                            'PASS 12 P/F-only closed loops','PASS PID modes: 470187 checks'],
 'pid-isolation-ui.log':['42 checks'],
 'control-regression.log':['fixed contract adds 0','PASS exact 2D/3D control equivalence',
                            'PASS all six world-perception algorithm switches'],
 'pid-isolation-release-build.log':['VMP executable ready:'],
}
logs=[]
for name,needles in required.items():
    path=out/name;body=path.read_text(encoding='utf-8-sig',errors='replace')
    for needle in needles:assert needle in body,(name,needle)
    logs.append({'path':str(path),'sha256':sha(path),'checks':needles})
files=['src/control/recovered_aim_controller.h','src/control/recovered_aim_controller.cpp',
       'src/runtime/pid_runtime_state.h','src/runtime/motion_feedback_window.h',
       'src/runtime/aim_loop.cpp','src/runtime/world_state.h','src/runtime/world_state.cpp',
       'qt_ui/widgets/PidAlgorithmSelector.h','tests/controller_dynamics/test_pid_isolation.cpp',
       'tests/controller_dynamics/run_pid_isolation.py','tests/world_model_tests/test_logic.cpp',
       'tests/latency_pipeline/finalize_pid_isolation.py','docs/控制层调参手册.md']
manifest={
 'date':'2026-11-07','status':'PROTECTED_BUILD_AND_PID_STATE_ISOLATION_CHECKS_PASSED',
 'feature':'Three independent PID control chains with independent feedback, path and world-perception state',
 'exe':str(exe),'size':exe.stat().st_size,'sha256':sha(exe),'native_sha256':state['nativeSha256'],
 'build_entry':'build-vmp.ps1','build_state':state,'pe_sections':sections,
 'ownership':['per-algorithm target tracker, world memory and target switch policy',
              'per-algorithm aimpoint, dynamic FOV, PID I/D/quantization state',
              'per-algorithm observer, lead transitions, follow and Smith compensation',
              'per-algorithm feedback window/sample clock and path driver',
              'per-algorithm runtime world observations, identity memory and decisions'],
 'switch_behavior':'reset controller and world histories; cancel unsent movements; preserve independent copies of already-successful physical send facts',
 'unchanged_inputs':['detector/depth results','physical successful-send facts'],
 'numeric_tuning':'same parameter bank values remain shared across algorithm choices; no INI/JSON schema change',
 'checks':{'pre_split_complete_controller_steps':14400,'isolation_assertions':290636,
           'historical_pid_steps':27000,'observed_historical_controller_steps':2400,
           'pf_closed_loops':12,'pid_mode_assertions':470187,'ui_ini_json_checks':42,
           'all_six_controller_and_world_transitions':'PASSED','fresh_empty_motion_world_regressions':'PASSED'},
 'existing_failure':{'test':'motion_timing','state':'previously recorded, not rerun or changed by this task',
                      'classic_and_historical_steady':44.8129,'threshold':40},
 'limits':['This change implements ownership separation; it does not claim to fix the preceding occasional-jitter report.',
           'No real game, Janus, USB or HDMI end-to-end performance comparison.',
           'The controller implementations reuse stateless code; each active algorithm owns separate mutable instances.',
           'Physical successful sends are retained as facts because they may still be reflected by future images.'],
 'validation_logs':logs,
 'sources':[{'path':str(root/'Apotheosis'/f),'sha256':sha(root/'Apotheosis'/f)} for f in files],
}
(out/'pid-isolation-validation.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding='utf-8')
index=out/'validation.json'
previous=json.loads(index.read_text(encoding='utf-8-sig')) if index.exists() else {}
current=dict(manifest)
current['previous_validation']=previous.get('previous_validation') if previous.get('sha256')==manifest['sha256'] and previous.get('feature')==manifest['feature'] else previous
index.write_text(json.dumps(current,ensure_ascii=False,indent=2),encoding='utf-8')
report=f'''三套 PID 控制链独立：实现与验证（2026-11-07）

已核对原对话《你拉去下关于控制器改动的commit 按照时间 改动内容给我列一下》：
原要求是当前PID与26日重构方案并存、配套提前量，再增加经典测试版。
2026-11-07 用户明确要求跟踪器等也不共用；本次按最新要求拆分完整状态所有权。

交付：{exe}
大小：{manifest['size']} 字节
SHA256：{manifest['sha256']}
固定build-vmp.ps1、原local-release缓存、原VMP项目构建完成，原生和保护哈希与state.json一致。

三套各自持有：跟踪器、选靶/身份记忆、动态FOV和瞄点、PID积分/微分/量化余量、
速度观测、提前量、跟随/Smith、反馈窗口和采样时钟、移动轨迹状态。
观测/经典/测试版为三个独立类型实例，模式固定，只更新当前实例。
世界模型在runtime外层的感知记忆、观测缓存和选靶决定也按算法独立。
切换清理各链历史及未发送移动，切回不恢复旧目标。
检测和深度仍作为输入；成功发送的真实事件分别复制进三套自己的反馈窗口，
切换时仅重置采样时钟，保留已发送而可能尚未体现在图像中的物理事实。
用户同档参数数值仍共用，默认/第二/开镜档算法编号与INI/JSON规则不变。
界面提示和调参手册已更新。

验证：14400步完整控制器与拆分前对照，包括三模式、60/240Hz、世界模型开关、
噪声、空帧/旧帧、短暂准星丢失、目标类别变化、FF/Smith/预测和补偿重置；
主动污染非当前控制链后，当前链输出不受影响；290636项专项断言通过。
六种算法切换均验证重新建立跟踪/观测/PID，反馈窗口/轨迹为不同对象，
物理在途发送事件保留、重复帧不重放、切回时钟/轨迹不续接。
世界模型六种切换验证身份、观测缓存、选靶决定不跨算法。
27000步历史PID、2400步旧观测完整控制器、12组经典测试版P+FF闭环，470187断言通过。
选择器/INI/JSON/旧配置42项通过；有效空帧、动态瞄点与世界模型回归通过。

历史motion_timing失败保留：steady44.8129超过40，本次未重测或修改该测试。
此次实现状态拆分，不宣称解决此前偶发抖动；未做真实游戏、Janus或端到端性能对照。
未修改/构建授权、启动器、模型加密器、服务器或固件，未刷硬件。
临时独立测试EXE和对象已清理；保留原主构建缓存、历史基线和本次证据。

入口：Apotheosis/tests/controller_dynamics/run_pid_isolation.py
回归：Apotheosis/tests/latency_pipeline/run.py --control-regression
验收：Apotheosis/tests/latency_pipeline/finalize_pid_isolation.py
证据：pid-isolation*.log、pid-isolation-validation.json、control-regression.log。
'''
(out/'三套PID独立控制链验证.txt').write_text(report,encoding='utf-8')
print(json.dumps({k:manifest[k] for k in ['exe','size','sha256','checks']},ensure_ascii=False,indent=2))
