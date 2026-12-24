"""Summarize the offline experiment; optionally render its saved traces."""
from pathlib import Path
import csv
import hashlib
import json
import math

root = Path(__file__).resolve().parents[3]
out = root / 'build/local-release/pipeline-checks'
def read(name):
    return list(csv.DictReader((out/name).open(encoding='utf-8')))
def trace(index):
    return read(f'observed-jitter-isolation-{index}.csv')
scenarios = read('observed-jitter-user-settings.csv')
isolation = read('observed-jitter-isolation.csv')
assert len(scenarios) == 6048
assert sum(int(r['reference_mismatches']) for r in scenarios if r['mode']=='1') == 0
original, switched = trace(0), trace(9)
assert original == switched
assert all(int(r['output']) == 0 for r in original if float(r['time'])<4)
first = next(r for r in original if abs(float(r['true_error']))>5)
assert int(first['target_id']) == 1
assert all(int(r['target_id']) == 1 for r in original if float(r['time'])<=float(first['time']))
assert all(r['output']==r['reference_output'] for r in original)
assert float(isolation[0]['peak_px'])>100
assert all(float(isolation[v]['peak_px'])<2 for v in [3,4,5,7,8])
assert float(isolation[6]['peak_px'])>100
near = [r for r in scenarios if r['mode']=='1' and r['kp']=='2' and r['ff']=='0'
        and float(r['actual_ms']) in (16,20,23,28)]
assert max(float(r['peak_px']) for r in near)<1.1
core = root/'Apotheosis/src/control'
files = [core/'recovered_aim_controller.cpp',core/'recovered_aim_controller.h',
         core/'recovered_tracker.cpp',core/'target_velocity_observer.h',
         core/'observed_smith_lead.h',root/'Apotheosis/src/runtime/motion_feedback_window.h']
manifest = {
    'date':'2026-11-07', 'kind':'offline reproduction; not a live game/device measurement',
    'production_source_modified':False,
    'user_settings':{'delay_ms':23,'x_px_per_count':.345,'y_px_per_count':.345,
                     'segment':5,'lead':1,'kp_tested':[4,2],'ff_tested':[.05,0]},
    'assumed_plant':{'axis':'X only','capture_hz':240,'render_hz':[60,120,144,240],
                    'image_age_ms':[10,30,50], 'command_delay_before_render_ms':[8,16,20,23,28,32],
                    'duration_s':8,'initial_error_px':.32,'box_width_px':24,'box_height_px':80,
                    'hardware_io':False,'model_inference':False,'path_shaping':False},
    'user_settings_scenarios':len(scenarios),'observed_scenarios':2016,
    'observed_historical_reference':'74cc2e1', 'observed_reference_mismatches':0,
    'calibrated_isolation':isolation,
    'paired_failure':{'variant':0,'noise':'one +2px detector offset lasting 3 capture frames after t=4s',
                      'image_age_ms':50,'actual_command_delay_ms':28,'render_hz':144,
                      'effective_delay_ms':'28 to <34.945; calibration remains 23',
                      'pre_pulse_nonzero_outputs':0,'switched_trace_identical':True,
                      'switch_test_scope':'controller-internal warmup/reset; both experiments start with a new feedback window',
                      'first_error_over_5px':first,'target_id_stable_until_first_over_5px':True},
    'low_gain_zero_ff_near_delay_peak_px':max(float(r['peak_px']) for r in near),
    'limits':['Image age, actual device/render timing and detector pulse are assumptions, not measurements of the supplied video.',
              'Reference equality here covers the controller given the same inputs, not the old full application.',
              'No causal claim about the user video; no production fix or hardware experiment performed.',
              'Legacy uncalibrated experiments are retained separately and do not explain the calibrated user setup.',
              'The pre-existing motion_timing failure has not been changed or claimed passed.'],
    'production_exe_sha256':hashlib.sha256((root/'Release/Apotheosis.exe').read_bytes()).hexdigest().upper(),
    'source_sha256':{str(f.relative_to(root)):hashlib.sha256(f.read_bytes()).hexdigest() for f in files}}
(out/'observed-jitter-validation.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding='utf-8')
report = f'''观测 PID 偶发抖动离线复现（2026-11-07）

结论：在已开启延迟校准的路径里复现了“稳定后受小扰动，随后反向修正逐渐放大”的条件。
这是模拟条件下的同类现象，不是用户现场根因的确认。

用户已确认：延迟23ms，X/Y转换0.345px/count，分段5，提前量1；持续按住且没有手动移动。
用生产控制器、生产移动反馈窗口、旧74cc2e1观测控制器，运行6048组用户参数场景。
其中2016组观测模式与旧控制器逐帧输出对照，差异数为0。

代表性失败场景：240Hz采集、144Hz渲染，假定图像到达时已有50ms，
命令生效为发送后28ms再向上对齐渲染帧（实际28～不足34.945ms），保存校准仍为23ms。
这是额外模拟假设，视频和用户口述都未证实这两个实际时间。
目标静止，初始误差0.32px，前4秒没有移动输出。
4秒处仅向检测框加入+2px偏移，保持3帧后恢复。
P=4、FF=0也会振荡；首次真实误差超过5px发生在{float(first['time']):.6f}s，目标ID仍为1。
同样输入送入10月26日观测控制器，所有输出一致。
先运行经典再切回观测，与直接启动观测的完整轨迹一致。
该切换对照只验证控制器内部重置；两轮使用新建反馈窗口，未验证运行时保留的外部反馈和设备队列。

对照（其余条件相同；最大误差含扰动后全段，不是实机测量）：
P=4、FF=0：{isolation[0]['peak_px']}px
P=4、FF=.05：{isolation[1]['peak_px']}px
P=2、FF=.05：{isolation[2]['peak_px']}px
P=2、FF=0：{isolation[3]['peak_px']}px
P=4、FF=0，诊断中只把观测年龄输入置零：{isolation[4]['peak_px']}px
P=4、FF=0，使用模拟器已知的真实生效反馈及未生效移动：{isolation[5]['peak_px']}px
P=4、FF=0，仅提前量改0：{isolation[6]['peak_px']}px
P=4、FF=0，反馈校准改32ms：{isolation[7]['peak_px']}px
P=4、FF=0，仅图像年龄假设由50ms改30ms：{isolation[8]['peak_px']}px

解释：反馈匹配的是“按保存校准推算的鼠标生效时间”，并非游戏实际生效回执。
匹配偏差会让静止目标在速度观测器中出现残余速度。
ObservedSmithLead会把这个速度乘图像年龄，再加回PID所追逐的瞄点。
实验中即使FF为0、用户提前量为0，这条年龄外推支路仍然存在。
这可形成重复修正。置零年龄输入是定位用的消融实验，不是已验证的正式修复。

限制：同时P=2且FF=0，在16～28ms命令延迟假设的用户参数场景中，最大误差仅
{manifest['low_gain_zero_ff_near_delay_peak_px']}px，没有复现大幅振荡。
因此如果用户已经同时采用这两个参数仍明显抖动，本实验还没有覆盖到现场触发条件。
本次只模拟单轴、线性计数到像素转换，没有模型推理、真实采集、Janus/HID、轨迹整形和游戏。
不能把测试的极端误差数值当成视频抖动幅度。

建议后续记录：同一捕获帧的原始/跟踪框、目标ID、速度观测、
实际图像年龄、已发送事件时间、motionEventSum、pendingMotionPx、
manual lead、Smith年龄项/handback、最终PID和设备发送，以核对现场是否出现同一因果链。
现有Kx日志能关联检测/控制/发送，但不包含全部观测内部量。

正式源码、用户配置和硬件均未改动；未重新构建主程序。
Release/Apotheosis.exe SHA256：{manifest['production_exe_sha256']}
未重测或掩盖已有motion_timing失败。
复现入口：Apotheosis/tests/controller_dynamics/run_observed_jitter.py
汇总证据：observed-jitter-validation.json、observed-jitter-user-settings.csv、
observed-jitter-isolation.csv及observed-jitter-isolation-*.csv。
'''
(out/'观测PID抖动复现.txt').write_text(report,encoding='utf-8')
print('Verified 6048 user-settings scenarios, 2016 observed reference comparisons, 10 isolation variants.')
try:
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
except ImportError:
    print('Plot skipped: matplotlib unavailable; CSV/JSON/report are complete.')
else:
    plt.rcParams['font.sans-serif']=['Microsoft YaHei','SimHei','DejaVu Sans']
    plt.rcParams['axes.unicode_minus']=False
    fig,axes=plt.subplots(2,1,figsize=(11,7),sharex=True,layout='constrained')
    for v,label,color in [(0,'P=4、FF=0，校准23ms','#b63a46'),
                           (3,'同时 P=2、FF=0','#34845b'),
                           (4,'诊断：观测年龄输入置零','#2678b4'),
                           (7,'诊断：反馈校准32ms','#bd821e')]:
        rows=[r for r in trace(v) if 3.7<=float(r['time'])<=6]
        axes[0].plot([float(r['time']) for r in rows],[float(r['true_error']) for r in rows],label=label,lw=1.2,color=color)
    axes[0].set_ylabel('模拟真实误差 / px');axes[0].legend(loc='upper left',fontsize=9,ncol=2)
    visible=[r for r in original if 3.7<=float(r['time'])<=6]
    times=[float(r['time']) for r in visible]
    axes[1].plot(times,[float(r['velocity'])*.05 for r in visible],label='观测速度 × 50ms 图像年龄',color='#b63a46',lw=1.1)
    axes[1].plot(times,[float(r['manual_lead']) for r in visible],label='用户提前量分支',color='#2678b4',lw=1.1)
    axes[1].set_ylabel('附加位移 / px');axes[1].set_xlabel('模拟时间 / s');axes[1].legend(loc='upper left',fontsize=9)
    for ax in axes:
        ax.axvspan(4.03,4.03+3/240,color='#d9ae45',alpha=.28)
        ax.axhline(0,color='gray',lw=.5);ax.grid(alpha=.2);ax.set_xlim(3.7,6)
    fig.suptitle('已校准路径的离线复现：稳定后，短暂框偏移触发振荡',fontsize=14)
    axes[0].set_title('额外假设：图像年龄50ms；生效延迟28ms后对齐144Hz渲染。未测得用户现场具有这些时间。',loc='left',fontsize=9,pad=10,color='#555555')
    fig.savefig(out/'observed-jitter-reproduction.png',dpi=160)
    plt.close(fig)
