"""Validate and package the v1.20 diagnostic firmware and standalone recorder.

Does not connect to or flash a board. Run after the native and UDP integration tests.
"""
from datetime import datetime, timedelta, timezone
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import sys
from zipfile import ZipFile, ZIP_DEFLATED

root = Path(__file__).resolve().parents[2]
firmware = root/'Janus/firmware'
sys.path.insert(0, str(firmware/'tools'))
from check_irq_vectors import check
from release_injection_latency import validate_hex


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mixed-speed', action='store_true', help='package the 1.20 mixed-speed repair build')
    args = parser.parse_args()
    if args.mixed_speed:
        parser.error('mixed-speed-fix has been withdrawn after a customer keyboard regression; use release_firmware.py for 1.20-r2')
    mixed = args.mixed_speed
    build = root/('build/km002-v120-mixed-speed' if mixed else 'build/km002-v120')
    native_count = 31 if mixed else 30
    obj = build/'obj'
    exe = root/'build/janus-diag-recorder/JanusDiagnosticRecorder.exe'
    config = (firmware/'User/app_cfg.h').read_text(encoding='utf-8')
    assert re.search(r'FW_VERSION\s+0x0120u', config)
    assert re.search(r'FW_API_VERSION\s+6u', config)
    sources = {}
    for source in (firmware/'User').iterdir():
        if source.suffix in ('.c', '.h'):
            assert source.read_bytes() == (build/'User'/source.name).read_bytes(), source
            sources[str(source.relative_to(root))] = sha(source)
    assert not check(obj/'km002.elf')
    binary = (obj/'km002.bin').read_bytes()
    validate_hex(obj/'km002.hex', binary, 0)
    validate_hex(obj/'km002_0x08000000.hex', binary, 0x08000000)
    native = (root/('build/native-v120-mixed-tests.txt' if mixed else 'build/native-v120-final-tests.txt')).read_text(encoding='utf-8-sig')
    assert f'100% tests passed, 0 tests failed out of {native_count}' in native
    integration = (root/'build/recorder-v120-integration.txt').read_text(encoding='utf-8-sig')
    assert integration.count('PASS: API ') == 4 and 'Traceback' not in integration
    assert '19 checks, 0 failures' in (root/('build/fast-emit-v120-mixed.txt' if mixed else 'build/fast-emit-v120.txt')).read_text(encoding='utf-8-sig')
    cross = (root/('build/firmware-v120-mixed-build.txt' if mixed else 'build/firmware-v120-final-build.txt')).read_text(encoding='utf-8-sig')
    assert 'error:' not in cross and 'Full firmware image' in cross
    ram = int(re.search(r'RAM:\s+(\d+) B', cross)[1])
    pe = exe.read_bytes()
    offset = struct.unpack_from('<I', pe, 0x3C)[0]
    assert pe[offset:offset+4] == b'PE\0\0' and struct.unpack_from('<H', pe, offset+4)[0] == 0x8664
    for source in [root/'Janus/diagnostics/recorder.cpp', *list((root/'Janus/host/janus').glob('*.cpp')),
                   *list((root/'Janus/host/janus').glob('*.h'))]:
        assert source.stat().st_mtime <= exe.stat().st_mtime, 'rebuild recorder after editing '+str(source)
    release = root/('dist/Janus-v1.20-mixed-speed-fix-20261030' if mixed else 'dist/Janus-v1.20-diagnostics-20261030')
    release.mkdir(parents=True, exist_ok=True)
    shutil.copy2(obj/'km002.hex', release/'Janus-v1.20.hex')
    shutil.copy2(exe, release/'JanusDiagnosticRecorder.exe')
    guide = '''Janus 1.20 诊断版 + 独立记录工具

一、更新固件
按原有烧录流程刷入 Janus-v1.20.hex，重新连接盒子。
这是诊断版，用于收集单插/混插时的问题。ROG/NKRO 兼容修复需根据记录继续处理。
本包已经完成编译和模拟测试，尚未在实际盒子及客户接收器上验收。

二、记录问题
1. 双击 JanusDiagnosticRecorder.exe，无需安装 Python。
2. 选择 Janus 的 CH346 串口，波特率保留“自动探测”。
   若该串口被主程序占用，先关闭主程序；也可以使用另一路未占用的 Janus 串口。
   如使用网口，切换到“网口 UDP”，填写盒子的实际 IP 和端口。
3. 点击“开始记录”，选好 ZIP 保存位置，等待连接成功。
4. 分别选择“仅鼠标”“仅键盘”“键鼠同时”，每次点击“标记阶段”。
   每组至少测试 15 秒，正常移动鼠标、按键，双插时复现延迟。
   需要时交换两个接收器端口，并标记“交换两个接收器端口”。
   保持设备输入 1K、Janus 性能模式输出 8K。
5. 点击“停止并保存”，再点“打开记录目录”，把生成的 ZIP 发回售后。

三、常见情况
1.19 固件也能运行此工具，但只能读取基础统计；完整端点记录需要 1.20。
记录过程中可插拔接收器，工具会重新识别。连续三轮没有有效状态会保存记录并结束。
软件异常退出时，可直接发回旁边保留的 .zip.jsonl 原始记录。
工具读取诊断信息，不下发键鼠动作，不修改板子波特率或保存配置。
板内耗时不能直接当成无线传输或游戏画面的端到端延迟。
'''
    if mixed:
        guide = guide.replace('Janus 1.20 诊断版 + 独立记录工具', 'Janus 1.20 混插延迟修复测试版 + 独立记录工具')
        guide = guide.replace('按原有烧录流程刷入 Janus-v1.20.hex，重新连接盒子。',
            '按原有烧录流程刷入本包 Janus-v1.20.hex，再让盒子完全断电重启。\n版本仍显示 1.20，请按压缩包名称区分与此前诊断版；不要刷回旧包。')
        guide = guide.replace('这是诊断版，用于收集单插/混插时的问题。ROG/NKRO 兼容修复需根据记录继续处理。',
            '本包针对“罗技无线鼠标 + ROG 无线键盘混插后鼠标明显延迟”。\n'
            '修复输入 HUB 因接入全速键盘而整条总线降速的问题；新增 SPLIT 混合速率访问，\n'
            '键盘报表分阶段调度，并覆盖枚举、LED、清 STALL 及克隆控制/OUT 的路由。\n'
            '保留输出 8K 与诊断 API 6。设备自身 1K 采样率不会因此变成 8K。\n'
            '此修复不等于已解决所有 ROG/NKRO 或混合 Report ID 的解析问题。')
        guide += '''
四、刷入后的验收
先确认鼠标单插、键盘单插都有输入，再测试键鼠双插；每阶段至少记录 20 秒。
双插时持续移动鼠标并按键。可以再交换两个接收器端口，观察是否有变化。
日志应显示罗技仍为 HS（speed=2），ROG 为 FS（speed=1），鼠标不再回落到 FS 的约 100Hz 轮询。
模拟回放验证：高速鼠标每秒 8000 次轮询机会，ROG 四端点各约 1000 次；这不是实机结果。
如任一设备无输入或仍有延迟，停止本轮并保存 ZIP，连同本包名称发回。
仍可按原烧录方法刷回此前保留的固件；无需修改保存配置。
'''
    (release/'使用说明.txt').write_text(guide, encoding='utf-8-sig')
    validation = dict(version='1.20', api=6, generated=datetime.now(timezone(timedelta(hours=8))).isoformat(),
        compiler='WCH GCC15 15.2.0', evt_commit='de8b9431e2c2f862d067a77d44859aee9e12e1d3',
        flash_bytes=len(binary), ram_bytes=ram, stack_reserved_bytes=8192,
        native_suites=native_count, recorder_simulator_cases=4, early_output_checks=19, irq_vectors=15,
        variant='mixed-speed-fix' if mixed else 'diagnostics',
        hardware_validation='not flashed or tested on physical peripherals',
        files={p.name: sha(p) for p in release.iterdir() if p.is_file() and p.name!='validation.json'},
        firmware_sources=sources)
    (release/'validation.json').write_text(json.dumps(validation, ensure_ascii=False, indent=2), encoding='utf-8')
    package = release.parent/(release.name+'.zip')
    with ZipFile(package, 'w', ZIP_DEFLATED) as archive:
        for p in sorted(release.iterdir()):
            if p.is_file():
                archive.write(p, p.name)
    with ZipFile(package) as archive:
        assert archive.testzip() is None
        assert archive.read('Janus-v1.20.hex') == (obj/'km002.hex').read_bytes()
        assert archive.read('JanusDiagnosticRecorder.exe') == exe.read_bytes()
    print(json.dumps(dict(package=str(package), bytes=package.stat().st_size,
                         sha256=sha(package), flash_bytes=len(binary), ram_bytes=ram), ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
