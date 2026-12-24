"""Check paired reproduction traces and export an offline report and figure."""
from pathlib import Path
import argparse
import csv
import hashlib
import json
import math

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / 'build/local-release/pipeline-checks/background-jitter'


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest().upper()


def load(name):
    with (OUT / name).open(encoding='utf-8') as stream:
        return list(csv.DictReader(stream))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cleanup-blocked', action='store_true')
    args = parser.parse_args()
    rows = load('summary.csv')
    cases = {r['case']: r for r in rows}
    assert len(rows) == len(cases) == 932
    manifest = json.loads((OUT / 'run-manifest.json').read_text(encoding='utf-8'))
    release = ROOT / 'Release/Apotheosis.exe'
    assert manifest['release_sha256_before'] == manifest['release_sha256_after'] == sha(release)
    for record in manifest['sources'] + manifest['logs']:
        assert sha(Path(record['path'])) == record['sha256']

    # Exact-centre equilibrium isolates the extra candidate as the disturbance.
    quiet = [r for r in rows if r['kind'] == '0']
    assert all(int(r['nonzero_outputs']) == 0 and float(r['peak_true_error_px']) == 0 for r in quiet)
    far = [r for r in rows if r['case'].startswith('case-') and r['kind'] in ('1', '2', '8')]
    assert all(int(r['nonzero_outputs']) == int(r['id_changes']) == 0 for r in far)
    static = cases['case-m1-w0-c0-k14']
    closed = cases['case-m1-w0-c1-k14']
    assert int(static['id_changes']) == int(closed['id_changes']) == 0
    assert int(static['false_selected_frames']) > 300 and int(static['reversals']) > 60
    assert float(static['peak_base_px']) == 6 and float(static['peak_control_px']) > 11
    assert float(closed['peak_true_error_px']) > 14 and int(closed['reversals']) > 60
    world = cases['case-m1-w1-c1-k14']
    assert world['rms_true_error_px'] == closed['rms_true_error_px']
    classic = cases['case-m0-w0-c1-k14']
    assert float(classic['peak_true_error_px']) < float(closed['peak_true_error_px'])
    low = next(r for r in rows if r['case'].startswith('ablation') and all(r[k] == v for k, v in
        dict(nms='1', closed='1', kp='2', ff='0', lead='0').items()))
    nms = next(r for r in rows if r['case'].startswith('ablation') and all(r[k] == v for k, v in
        dict(nms='1', closed='1', kp='4', ff='0.05', lead='1').items()))
    assert float(low['peak_true_error_px']) > 7 and int(low['id_changes']) == 0
    assert nms['rms_true_error_px'] == closed['rms_true_error_px']
    missed = cases['case-m1-w0-c1-k6']
    assert int(missed['id_changes']) > 0 and int(missed['reversals']) > 0
    pulse = cases['timing-131']
    assert pulse['kind'] == '12' and int(pulse['false_selected_frames']) == 3
    assert int(pulse['id_changes']) == 0 and float(pulse['tail_true_error_px']) > 10
    matched_pulse = cases['timing-83']
    assert matched_pulse['actual_ms'] == '23' and matched_pulse['render_hz'] == '0'
    assert float(matched_pulse['tail_true_error_px']) < 1

    selected = {key: cases[key] for key in (
        'case-m1-w0-c1-k0', 'case-m1-w0-c1-k1', 'case-m1-w0-c0-k14',
        'case-m1-w0-c1-k14', 'case-m0-w0-c1-k14', 'case-m1-w1-c1-k14',
        'case-m1-w0-c1-k6', 'timing-131', 'timing-83')}
    selected['nms_reduced_gain_ff_lead_zero'] = low
    selected['production_nms_observed'] = nms
    for name in {r['case'] for r in selected.values()}:
        for row in load(name + '.csv'):
            assert all(math.isfinite(float(v)) for v in row.values())
    result = dict(
        date='2026-11-08', kind='offline causal reproduction of synthetic background candidates',
        scenarios=len(rows), production_source_modified=False, release_exe_modified=False,
        release_sha256=sha(release), hardware_io=False, model_inference=False,
        confirmed_user_settings=dict(algorithm='observed', delay_ms=23, x_px_per_count=.345,
            y_px_per_count=.345, segment=5, lead=1, aim_key='continuously held', manual_mouse_motion=False),
        video_visible_settings=dict(kp=4, ki=0, kd=0, ff_x=.05, ff_y=0, deadzone=2),
        assumed_inputs=dict(frame_width=640, frame_height=640, capture_fps=240,
            image_age_ms=30, true_box=[24,80], false_offset_px=[6,0], false_box=[24,80],
            real_confidence=.9, false_confidence=[.86,.96], alternation_hz=12,
            world_tested=[False,True], one_axis_linear_camera=True),
        findings=[
            'A distant separate same-class false detection does not disturb an intact stable lock in these tests',
            'Overlapping competing observations can share one retained track ID and alternate its measured position',
            'Synthetic alternating positions create observed velocity and image-age prediction despite a stationary true object',
            'Actual raw-YOLO NMS at IoU 0.5 still reproduces the alternating-observation mechanism',
            'Reduced P=2, FF=0 and lead=0 still permit smaller forced shaking',
            'World memory does not distinguish overlapping observations that retain the same identity',
            'Real-target misses plus a distant false candidate can instead trigger target switches',
            'Three frames of false input can excite continued oscillation under assumed timing mismatch; matched-delay pulse settles'],
        selected_results=selected,
        limits=[
            'Synthetic candidates are supplied to the production controller; no replay through the user model or game',
            'The source video is a remote-desktop recording at about 30.94 fps; no 240 Hz raw detections are available',
            'No proof that an observed extra video box is a false positive, overlaps the locked target, or has these confidence values',
            'Image age and device/render timings are assumptions; enabling calibration does not verify all of them',
            'No unqualified claim that this is the cause of the original video or that a production fix has been delivered',
            'The three current controller instances are already isolated; shared PID instances are not required to reproduce this mechanism',
            'No hardware, configuration, production controller, protected release or prior validation index changed'],
        verification=manifest)
    extra = [Path(__file__), Path(__file__).with_name('run_background_jitter.py')]
    extra += sorted((ROOT / 'Apotheosis/src/control').glob('*.h'))
    extra += [ROOT / 'Apotheosis/src/detector/raw_yolo_postprocess.h', ROOT / 'Apotheosis/src/runtime/motion_feedback_window.h']
    result['additional_source_hashes'] = [dict(path=str(p), sha256=sha(p)) for p in extra]
    if args.cleanup_blocked:
        result['cleanup'] = dict(status='blocked_by_automatic_approval_policy', reason='blocked by policy',
            retained_helpers=['background-jitter.exe'] + [f'background-{i}.obj' for i in range(6)],
            alternative_deletion_attempted=False)
    (OUT / 'validation.json').write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
    report = f'''背景误识别与偶发抖动：离线复现（2026-11-08）

结论：复现出“额外检测框使原跟踪身份的位置来回跳，进入观测/预测后输出反向摆动”的机制。
不能据此断言原视频就是同一根因。此前直接排除控制链过早；本实验表明检测结果和控制链可以共同形成抖动。
用户本轮要求复现，本轮只新增复现实验与证据，没有修改正式控制器或发布EXE。

实验调用当前生产 RecoveredAimController、RecoveredDualTracker、MotionFeedbackWindow，
另用实际 raw-YOLO NMS 做对照。三套控制器均为当前独立实例，未复用其它PID的状态。
共{len(rows)}个确定性场景：三算法、世界模型开关、仅控制器与线性单轴闭环、误框远近/大小、
闪现/持续/置信度交替、真框漏检、帧序变化、P/FF/提前量与延迟假设。
没有模型推理、硬件动作、真实鼠标/USB/Janus或游戏验收。

用户确认参数：观测PID；持续按住瞄准键、手动鼠标不动；校准23ms、XY各0.345像素/计数、
分段5、提前量1。原视频16秒截帧可读到P=4、I=D=0、X FF=0.05、Y FF=0、死区2。
其余新增假设：640×640、240Hz、图像年龄30ms、真框24×80、误框同尺寸且同类别，
中心偏移X=6px。误框在1～4秒持续存在，置信度在0.86和0.96之间以12Hz交替；真框0.90。
这些具体框/置信度/频率是可复现输入，不是从视频量出的原始检测结果。

关键结果（模型像素数，仅用于方案对照）：
1. 单真框：输出0，稳定。额外远框偏移160px，真框持续可见：输出0，稳定。
2. 近处重叠误框：即使相机和鼠标回路完全不动，目标ID始终不变，基础瞄点在0与6px间切换，
   观测速度峰值{static['peak_velocity']}px/s、预测后控制瞄点峰值{static['peak_control_px']}px，输出{static['reversals']}次反向。
3. 接入假定线性相机、真实延迟23ms（与校准相同，无额外渲染对齐）：
   观测PID真实误差峰值{nms['peak_true_error_px']}px，{nms['reversals']}次输出反向，ID切换0次。
   通过生产NMS（阈值0.5）后仍复现，说明不是只靠把重复框硬塞给下游才出现。
   同一输入经典PID峰值{classic['peak_true_error_px']}px；观测预测在此条件下放大了误差。
4. 同时P=2、FF=0、提前量=0：仍有{low['peak_true_error_px']}px峰值，{low['reversals']}次反向，ID切换0次。
   减小参数不等于消除检测/跟踪的源头跳变；提前量归零也不等于关闭图像年龄预测。
5. 世界模型开关的该重叠场景结果相同：相同身份仍可吃到变化后的观测位置。
6. 远处误框加上周期性真框漏检3帧：发生{missed['id_changes']}次ID变化，
   是另一条“丢靶后换到背景”的路径；世界模型默认丢失宽限在此独立远框场景能挡住换靶。

偶发一次后持续抖动的补充：误框只出现3帧、随后永久消失，默认匹配23ms时，
末尾误差{matched_pulse['tail_true_error_px']}px，能够恢复；在额外假设图像年龄30ms、
命令延迟28ms后再对齐144Hz渲染（校准仍23ms）时，3帧误框之后仍继续振荡，
全程ID无切换，末尾误差峰值{pulse['tail_true_error_px']}px。这只是不同时间条件的模拟，
没有测得现场存在28ms或144Hz，不能将这个数字当用户现场测量。

代码链路：
- recovered_tracker.cpp 的同类帧内合并、框关联允许近处变化框沿用旧ID；ID不变不代表观测框没换。
- raw_yolo_postprocess.h 的NMS按置信度逐帧保留重叠候选，可能先在上游形成位置交替。
- recovered_aim_controller.cpp 的观测分支使用原始观测中心更新速度，再按图像年龄生成预测。
- 因此“底部显示TRACKED/ID未变”不足以排除这类抖动，也不需要三套PID串状态才会出现。

原视频仅是约30.94fps的远程桌面录屏，画面里还有其它真目标与小检测框。
未把其中任一小框直接认定为误识别；未取得逐帧原检测框、置信度或真实时间记录，
故目前验证的是可能机制与可区分条件，不是已证实现场根因。
现场核对应关注：抖动前一帧原始框的坐标/尺寸/置信度、选中ID、速度观测、图像年龄、
成功发送时间及反馈，而不只看ID。若误框确实远离锁定框且真框完全没漏检，
本实验的“仅远框”结果并不支持它单独导致抖动，还须继续查实际帧序与检测输入。

证据：summary.csv、case-*.csv、timing-*.csv、ablation-*.csv、validation.json、reproduction.png。
复现：Apotheosis/tests/controller_dynamics/run_background_jitter.py
分析：Apotheosis/tests/controller_dynamics/analyze_background_jitter.py
正式EXE前后SHA256一致：{sha(release)}
未重新构建/保护主程序、未改配置、硬件、固件、冻结组件；未重测已有motion_timing/Janus历史失败。
'''
    if args.cleanup_blocked:
        report += '\n本轮临时专项EXE和6个对象逐文件清理被自动审批以 blocked by policy 拒绝，保留原构建缓存，未尝试其它删除方式。\n'
    (OUT / '背景误识别抖动复现.txt').write_text(report, encoding='utf-8')

    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    plt.rcParams['font.sans-serif'] = ['Microsoft YaHei', 'SimHei', 'DejaVu Sans']
    plt.rcParams['axes.unicode_minus'] = False
    fig, axes = plt.subplots(2, 1, figsize=(11, 7), layout='constrained')
    a = load('case-m1-w0-c0-k14.csv')
    a = [r for r in a if .95 <= float(r['time']) <= 1.35]
    t = [float(r['time']) for r in a]
    axes[0].plot(t, [0 for r in a], color='#27844a', lw=1.2, label='真目标：固定不动')
    axes[0].plot(t, [float(r['base_anchor']) for r in a], color='#2563a8', lw=1.5, label='同一ID的基础瞄点')
    axes[0].plot(t, [float(r['control_anchor']) for r in a], color='#b23d37', lw=1.5, label='观测 / 预测后的控制瞄点')
    axes[0].set_title('固定相机，不接鼠标回路：重叠框置信度交替，ID始终不变', fontsize=11)
    axes[0].set_ylabel('相对准星 / px')
    for name, label, color in [
        ('case-m1-w0-c1-k1', '远处独立误框：稳定', '#27844a'),
        (nms['case'], '近处重叠误框：观测PID（P=4）', '#b23d37'),
        (low['case'], '同一输入：P=2、FF=0、提前量=0', '#bd821e'),
        ('case-m0-w0-c1-k14', '同一输入：经典PID（P=4）', '#2563a8')]:
        data = [r for r in load(name + '.csv') if .95 <= float(r['time']) <= 2.0]
        axes[1].plot([float(r['time']) for r in data], [float(r['real_error']) for r in data], label=label, color=color, lw=1.15)
    axes[1].set_title('线性单轴闭环，校准与模拟延迟均为23ms：源头跳变可被观测预测放大', fontsize=11)
    axes[1].set_ylabel('真目标的模拟误差 / px')
    for ax in axes:
        ax.axhline(0, color='#999999', lw=.5); ax.grid(alpha=.18)
        ax.legend(loc='upper right', fontsize=8, ncol=2)
        ax.set_xlabel('模拟时间 / s')
    fig.suptitle('背景误识别可以触发抖动，但有具体条件', fontsize=16)
    fig.text(.5, -.015, '生产控制器离线复现 · 合成检测框 · 未验证用户现场框位置/置信度与图像年龄 · 非实机测量', ha='center', fontsize=9, color='#555555')
    fig.savefig(OUT / 'reproduction.png', dpi=150, bbox_inches='tight')
    plt.close(fig)
    print('PASS 932 scenario traces and paired causal checks; release EXE unchanged.')
    print(json.dumps(dict(near_observed_peak_px=closed['peak_true_error_px'], reduced_gain_peak_px=low['peak_true_error_px'],
                          id_changes=closed['id_changes'], report=str(OUT / '背景误识别抖动复现.txt')), ensure_ascii=False))


if __name__ == '__main__':
    main()
