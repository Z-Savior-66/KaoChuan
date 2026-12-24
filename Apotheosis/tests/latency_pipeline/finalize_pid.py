"""Record the three PID schemes, protected artifact and scoped check results."""
from pathlib import Path
import hashlib
import json
import struct
import subprocess

root = Path(__file__).resolve().parents[3]
out = root / 'build/local-release/pipeline-checks'
exe = root / 'Release/Apotheosis.exe'
native = root / 'build/local-release/vmp/Apotheosis.unpacked.exe'
state = json.loads((root / 'build/local-release/vmp/state.json').read_text(encoding='utf-8-sig'))

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()

assert sha(exe) == state['protectedSha256'].upper()
assert sha(native) == state['nativeSha256'].upper()
assert sha(exe) != sha(native)
data = exe.read_bytes()
pe = struct.unpack_from('<I', data, 60)[0]
table = pe + 24 + struct.unpack_from('<H', data, pe + 20)[0]
sections = [data[table+i*40:table+i*40+8].split(b'\0')[0].decode('ascii', errors='replace')
            for i in range(struct.unpack_from('<H', data, pe+6)[0])]
assert any(section.startswith('.apth') for section in sections)

required = {
    'pid-modes.log': ['PASS 27000 historical PID steps', 'PASS 2400 full observed-controller steps',
                      'PASS 12 P/F-only closed loops', 'PASS PID modes: 470187 checks',
                      'PASS all three modes retain fresh-empty loss handling'],
    'pid-ui.log': ['PASS PID selector UI', '42 checks'],
    'pid-regression.log': ['90% tests passed, 1 tests failed out of 10',
                           'motion_timing (Failed)', 'steady=44.8129'],
    'pid-baseline-timing.log': ['steady=44.8129', 'FAIL timing mismatch'],
    'pid-other-regressions.log': ['fixed contract adds 0', 'PASS exact 2D/3D control equivalence',
                                 'PASS configuration migration, round-trip and bounds'],
}
logs = []
for name, needles in required.items():
    path = out / name
    body = path.read_text(encoding='utf-8-sig')
    for needle in needles:
        assert needle in body, (name, needle)
    logs.append({'path': str(path), 'sha256': sha(path), 'checks': needles})

files = [
    'src/control/recovered_pid.h', 'src/control/recovered_pid.cpp',
    'src/control/recovered_aim_controller.h', 'src/control/recovered_aim_controller.cpp',
    'src/control/lead_error_builder.h', 'src/control/observed_smith_lead.h',
    'src/config/config.cpp', 'qt_ui/pages/AimSettingsPage.cpp',
    'qt_ui/widgets/PidAlgorithmSelector.h', 'qt_ui/widgets/AimControllerFile.h',
    'qt_ui/remote/LanTuningServer.cpp', 'tests/controller_dynamics/test_pid_modes.cpp',
    'tests/controller_dynamics/prepare_pid_references.py', 'tests/controller_dynamics/CMakeLists.txt',
    'tests/latency_pipeline/test_pid_ui.cpp', 'tests/latency_pipeline/CMakeLists.txt',
    'tests/latency_pipeline/finalize_pid.py', 'docs/控制层调参手册.md',
]
manifest = {
    'date': '2026-11-03',
    'status': 'PROTECTED_BUILD_AND_TARGETED_PID_CHECKS_PASSED_WITH_EXISTING_BASELINE_FAILURE',
    'feature': 'Three complete PID control schemes with independent prediction semantics',
    'exe': str(exe), 'size': exe.stat().st_size, 'sha256': sha(exe),
    'native_sha256': sha(native), 'build_entry': 'build-vmp.ps1', 'build_state': state,
    'pe_sections': sections,
    'algorithms': {'0': '经典 PID（当前版，默认）', '1': '观测 PID（10 月 26 日重构版）',
                   '2': '经典 PID·测试版（P+FF 提前量回拉优化）'},
    'references': {name: subprocess.check_output(['git', 'rev-parse', name], cwd=root).decode().strip()
                   for name in ['4fd463e', '74cc2e1']},
    'checks': {'historical_pid_steps': 27000, 'full_observed_controller_steps': 2400,
               'pf_only_closed_loops': 12, 'pid_assertions': 470187, 'ui_config_checks': 42,
               'controller_ctest_passed': 9, 'controller_ctest_total': 10,
               'fresh_empty_and_world_regressions': 'PASSED'},
    'existing_failure': {'test': 'motion_timing', 'reference': '4fd463e',
                          'lead': 0, 'actual_delay_ms': 20, 'render_hz': 120,
                          'reference_steady': 44.8129, 'current_steady': 44.8129,
                          'threshold': 40, 'assertion_unchanged': True},
    'validation_logs': logs,
    'sources': [{'path': str(root/'Apotheosis'/name), 'sha256': sha(root/'Apotheosis'/name)} for name in files],
    'limits': ['No real game/Janus/USB/HDMI end-to-end performance or feel comparison was run',
               'P+FF closed-loop cases use modeled movement and cannot establish a millisecond latency benefit',
               'Classic PID stays unchanged; the existing motion_timing failure remains recorded',
               'Scheme choice is saved per parameter bank; numeric tuning is shared within each bank',
               'Common current selection/fresh-empty handling is retained rather than rolling back those fixes'],
}
(out/'pid-validation.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
index = out/'validation.json'
previous = json.loads(index.read_text(encoding='utf-8-sig')) if index.exists() else {}
current = dict(manifest)
if previous.get('sha256') == manifest['sha256'] and previous.get('feature') == manifest['feature']:
    current['previous_validation'] = previous.get('previous_validation')
else:
    current['previous_validation'] = previous
index.write_text(json.dumps(current, ensure_ascii=False, indent=2), encoding='utf-8')

report = f'''三套 PID 控制方案：实现与验证（2026-11-03）

交付：{exe}
大小：{manifest['size']} 字节
SHA256：{manifest['sha256']}
使用固定 build-vmp.ps1、原增量缓存及既有 VMP 项目，原生/保护哈希均与 state.json 一致。

入口：瞄准设置 → 瞄准控制器 → 控制方案。默认参数与开镜独立参数分别可选。
0 经典 PID：保留当前 PIDF、原跟踪速度、输出缺口提前量、经典 Smith 与跟随补偿。
1 观测 PID：恢复 74cc2e1 的 PID、独立速度观察、速度型提前量及过渡、观察年龄 Smith、配套跟随误差。
2 经典 PID·测试版：PIDF 与经典相同，提前瞄点改按已确认运动保持，不因 P/FF 已补足输出而回收。
每档数值共用，切换不自动换参数；切换清理旧控制状态。旧配置默认经典。
INI 保存三档方案；JSON v2 保存各组 algorithm，兼容导入 v1。局域网页同名选择。

用户复现条件：仅 P、F 和提前量，I、D、跟随补偿为 0；提前量越大，回收幅度越大。
固定 P/F 参数、FF 速度从尚未建立到跟上真实速度的回放中，经典版已建立的提前量回收到零；
测试版提前量不因这一 FF 变化而缩回。60/120/240/480Hz、三档提前量均覆盖。
测试版仍在真实急停、反向、失锁、不可靠图像及参数关闭时释放，保留经典输出限幅保护。
12 组量化移动模拟闭环（400px/s、80px 框、单位移动增益）仅 P+FF，提前量持续且停止后释放。
以上均为控制器/模拟结果，未做真实游戏、Janus、USB、显示端实测，不宣称延迟降低。

通过：27000 步历史 PID 对照（经典/测试版内核对照 4fd463e，观测版对照 74cc2e1）；
2400 步 26 日完整控制器对照，含提前量、FF、宏预测、Smith 与跟随补偿；
470187 项 PID 断言、42 项离屏选择器/INI/JSON/旧配置与失败原子性检查；
三套方案均保留有效空帧失锁及连续目标首结果响应；世界模型/2D/3D 等价回归通过。
选择器预览：{out/'pid-modes-ui.png'}（独立控件检查画面，非完整主程序截图）。

现存失败：controller_dynamics 的 CTest 为 9/10；motion_timing 失败未隐藏或修改。
无提前量、20ms 实际延迟、24ms 标定及 120Hz 渲染条件下，历史经典控制器和当前经典方案
同为 steady=44.8129，超过测试阈值 40；对应历史基线退出 1，CTest 退出 8。
该限制与本次三套方案/经典提前量专项结果分别记录。

证据：pid-modes.log、pid-ui.log、pid-regression.log、pid-baseline-timing.log、
pid-other-regressions.log、pid-build.log、pid-validation.json。
未刷写硬件、未改授权/启动器/服务器/模型工具。保留原构建缓存、原生 EXE 与 VMP 哈希记录。
'''
(out/'三套PID实现与验证.txt').write_text(report, encoding='utf-8')
print(json.dumps({'exe': str(exe), 'size': manifest['size'], 'sha256': manifest['sha256'],
                  'checks': manifest['checks'], 'existing_failure': manifest['existing_failure']},
                 ensure_ascii=False, indent=2))
