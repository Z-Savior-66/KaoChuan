"""Verify DHZ loopback evidence and the sole protected release; preserve history."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import struct

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / 'build/local-release/pipeline-checks'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def read(path):
    raw = path.read_bytes()
    return raw.decode('utf-16' if raw.startswith(b'\xff\xfe') else 'utf-8-sig', errors='replace')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cleanup-blocked', action='store_true', help='Record the observed automatic approval rejection')
    args = parser.parse_args()
    exe = ROOT / 'Release/Apotheosis.exe'
    vmp = ROOT / 'build/local-release/vmp'
    state = json.loads(read(vmp / 'state.json'))
    assert sha(exe) == state['protectedSha256'].upper()
    assert sha(vmp / 'Apotheosis.unpacked.exe') == state['nativeSha256'].upper()
    assert state['nativeSha256'] != state['protectedSha256']
    assert sha(ROOT / 'Apotheosis/client/launcher/protect/apotheosis.vmp') == state['projectSha256'].upper()
    raw = exe.read_bytes()
    pe = struct.unpack_from('<I', raw, 60)[0]
    table = pe + 24 + struct.unpack_from('<H', raw, pe + 20)[0]
    sections = [raw[table + 40 * i:table + 40 * i + 8].split(b'\0')[0].decode('ascii', errors='replace')
                for i in range(struct.unpack_from('<H', raw, pe + 6)[0])]
    assert any(s.startswith('.apth') for s in sections)
    assert 'VMP executable ready:' in read(OUT / 'dhz-release-build.log')
    logs = []
    test_sha = sha(Path(__file__).with_name('test_dhz.cpp'))
    for prefix in ('dhz-baseline', 'dhz-fixed'):
        results = json.loads(read(OUT / (prefix + '-results.json')))
        assert results['test_sha256'] == test_sha
        assert results['records'] and all(r['exit_code'] == 0 for r in results['records'])
        for record in results['records']:
            assert sha(Path(record['log'])) == record['sha256'], record['name']
        for source in results['sources']:
            if prefix == 'dhz-fixed':
                assert sha(Path(source['path'])) == source['sha256'], source['path']
        logs.append(results)
    baseline = read(OUT / 'dhz-baseline-test.log')
    assert all(s in baseline for s in ('dropped initial registration leaves hotkeys unavailable',
                                      'subscription source differs from report port',
                                      'old destructor disables replacement monitor'))
    fixed = read(OUT / 'dhz-fixed-test.log')
    assert all(s in fixed for s in ('initial registration automatically recovers',
        'registration and report use the same socket', 'replacement survives delayed old destructor',
        'quiet long hold and simulated box restart', '32 button combinations',
        'keyboard-only lifecycle and independent endpoints', 'invalid endpoints and protocol encoding'))
    count = int(re.search(r'PASS DHZ recovery: (\d+) checks', fixed).group(1))
    routing = read(OUT / 'dhz-input-routing.log')
    assert '180 mouse routing cases' in routing and 'real rule executor' in routing
    manifest = dict(
        date='2026-11-07', feature='DHZ Mini physical mouse monitor registration and recovery',
        status='PROTECTED_BUILD_AND_LOOPBACK_CHECKS_PASSED_HARDWARE_PENDING',
        exe=str(exe), size=exe.stat().st_size, sha256=sha(exe), build_state=state,
        build_entry='build-vmp.ps1', pe_sections=sections,
        symptom='User reports amber status and mouse hotkeys do not activate aim',
        software_findings=[
            'Original one-shot subscription remains unavailable if its first UDP packet is lost',
            'Original subscription originates at a different local UDP port from the advertised receiver',
            'Original delayed destructor unconditionally sends monitor(0), disabling a replacement listener'],
        changes=[
            'Register from the actual receiving socket, preserving selected local route',
            'Retry unconfirmed registration every 500 ms; renew after 2 s without reports in a background thread',
            'Per-endpoint monitor ownership prevents retired renewal and shutdown commands',
            'Keyboard-only secondary DHZ never subscribes to or disables mouse reports; duplicate endpoint rejected',
            'Validate five documented physical button fields; accept replies on either socket',
            'Keep physical long holds during quiet periods; do not substitute local PC mouse input',
            'Show receiving port and registration attempt count while waiting'],
        checks=dict(dhz_loopback_assertions=count, physical_button_combinations=32,
                    full_range_single_packet_moves=101, input_routing_cases=180,
                    original_defect_reproduction='PASSED', simulated_box_restart='PASSED',
                    keyboard_only_and_monitor_takeover='PASSED'),
        limits=[
            'Loopback fixture only; no physical DHZ Mini or game output was verified',
            'Same-port filtering is a modeled network condition, not a measurement of the user firewall',
            'User IP/Port/Rand, hardware model/firmware and firewall settings remain unverified',
            'Quiet mouse silence is not a disconnect signal because the protocol provides no proven heartbeat',
            'No PID behavior, Janus firmware, capture hardware or display settings changed',
            'Previous motion_timing and janus_net_bridge failures remain recorded and were not rerun'],
        validation_results=logs,
        build_log=dict(path=str(OUT / 'dhz-release-build.log'), sha256=sha(OUT / 'dhz-release-build.log')),
    )
    sources = [
        'Apotheosis/src/mouse/dhzbox_driver.h', 'Apotheosis/src/mouse/dhzbox_driver.cpp',
        'Apotheosis/src/Apotheosis.cpp', 'Apotheosis/qt_ui/pages/HardwarePage.cpp',
        'Apotheosis/tests/latency_pipeline/CMakeLists.txt',
        'Apotheosis/tests/latency_pipeline/test_dhz.cpp',
        'Apotheosis/tests/latency_pipeline/run_dhz.py',
        'Apotheosis/tests/latency_pipeline/finalize_dhz.py',
    ]
    manifest['sources'] = [dict(path=str(ROOT / p), sha256=sha(ROOT / p)) for p in sources]
    helper = OUT / 'ui/dhz_recovery_check.exe'
    if args.cleanup_blocked:
        assert helper.exists()
    manifest['cleanup'] = dict(helper=str(helper), retained=helper.exists(),
        status='blocked_by_automatic_approval_policy' if args.cleanup_blocked else 'cache_state_observed',
        rejection_reason='blocked by policy' if args.cleanup_blocked else None,
        retried_with_alternative_deletion_method=False)
    (OUT / 'dhz-validation.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    index = OUT / 'validation.json'
    previous = json.loads(read(index)) if index.exists() else {}
    current = dict(manifest)
    current['previous_validation'] = previous.get('previous_validation') if (
        previous.get('sha256') == manifest['sha256'] and previous.get('feature') == manifest['feature']) else previous
    index.write_text(json.dumps(current, ensure_ascii=False, indent=2), encoding='utf-8')
    report = f'''DHZ Mini 鼠标回报修复与验证（2026-11-07）

用户现象：鼠标主盒子，界面显示黄色，按鼠标瞄准键不能触发瞄准。
黄色表示 UDP 发送端已经建立，但尚未收到有效物理鼠标回报；因此瞄准热键没有输入。
本轮没有用户盒子的 IP/Port/Rand、现场抓包或实体盒子，不能断言现场根因已验证。

已复现的旧代码故障：
1. 监听注册只发一次。模拟丢弃首包后，始终无法确认物理回报或读取瞄准热键。
2. 注册从控制端口发出，指定另一个临时端口收包。在仅允许原 UDP 流回复的
   模拟网络条件下无法回报。这是兼容性测试，不代表实测现场防火墙在阻断。
3. 同端点重连后，延迟销毁旧连接会发送 monitor(0)，关闭新连接的监听。

修复：监听注册从接收套接字发送；未确认每500ms后台重试，空闲2秒后台续订。
按盒子 IP/端口维护当前监听所有者，旧连接不再抢回或关闭新监听。
DHZ 键盘副盒子只发送键盘，不再操作鼠标监听；主副同端点明确拒绝。
监听同时兼容接收端口与控制源端口上的合法回报，校验五个物理按键字段。
正常长按期间无变化回报不会被合成松开；热键仍使用盒子物理状态。
黄色状态新增实际监听端口、注册尝试次数与 IP/Port/Rand/防火墙排查提示。
鼠标位移仍每次一包完整计数；未加入控制线程等待、主机拆包或本机鼠标兜底。

验证：原驱动回环复现通过；修复后{count}项专项断言通过，覆盖首包丢失恢复、
同端口注册、旧连接延迟销毁/不续订、长按保持、模拟盒子重启恢复、32种物理按键组合、
畸形报文、控制源端口回报、101次完整大位移单包、键盘角色和不同盒子独立性、
非法端点与Rand编码；生产输入路由180个用例及宏门控执行器回归通过。
这些是软件回环/模拟验证，未验证实体 DHZ、USB或游戏输出，现场仍需使用新版确认。

交付：{exe}
大小：{manifest['size']} 字节
SHA256：{manifest['sha256']}
固定 build-vmp.ps1 完成增量构建和原 VMP 项目保护，原生/保护哈希及.apth校验通过。
没有修改固件、PID、授权启动器、模型加密器、服务器；未刷硬件、改防火墙或部署。
既有 motion_timing 与 janus_net_bridge 的历史失败本次未重测，不宣称全套全绿。

协议核对参考：厂商《Dhzbox Mini 透传鼠标版本》说明书的公开镜像：
https://www.scribd.com/document/1077423048/Dhzbox-Mini-%E9%80%8F%E4%BC%A0%E9%BC%A0%E6%A0%87%E7%89%88%E6%9C%AC
仅核对 monitor 注册、五字段顺序、字母位移编码和完整位移语义；没有假设未文档化ACK。

复现入口：Apotheosis/tests/latency_pipeline/run_dhz.py --baseline
专项入口：Apotheosis/tests/latency_pipeline/run_dhz.py
验收入口：Apotheosis/tests/latency_pipeline/finalize_dhz.py
证据：dhz-baseline-*.log、dhz-fixed-*.log、dhz-input-routing.log、dhz-release-build.log、dhz-validation.json。
'''
    if args.cleanup_blocked:
        report += '\n临时专项EXE的逐文件删除被自动审批以 blocked by policy 拒绝，保留在原缓存中，未尝试其它删除方式。\n'
    (OUT / 'DHZMini修复验证.txt').write_text(report, encoding='utf-8')
    print(json.dumps({k: manifest[k] for k in ('exe', 'size', 'sha256', 'checks')}, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
