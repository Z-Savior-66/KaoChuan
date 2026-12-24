"""Deliver v1.14 and the rebuilt host app with scoped timing evidence.

Never opens a device, launches the app, or flashes firmware. Historical v1.13
board measurements remain explicitly separated from the new firmware build.
"""
from datetime import datetime, timedelta, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
from zipfile import ZipFile, ZIP_DEFLATED
from check_irq_vectors import check


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_hex(path, binary, alias):
    decoded = bytearray(len(binary))
    written = set()
    upper = 0
    eof = False
    for line in path.read_text().splitlines():
        assert line.startswith(':') and not eof
        record = bytes.fromhex(line[1:])
        assert len(record) == record[0] + 5 and sum(record) % 256 == 0
        kind = record[3]
        if kind == 4:
            upper = int.from_bytes(record[4:-1], 'big') << 16
        elif kind == 2:
            upper = int.from_bytes(record[4:-1], 'big') << 4
        elif kind == 0:
            address = upper + int.from_bytes(record[1:3], 'big') - alias
            end = address + record[0]
            assert 0 <= address < end <= len(binary)
            assert not written.intersection(range(address, end))
            decoded[address:end] = record[4:-1]
            written.update(range(address, end))
        elif kind == 1:
            assert record[0] == 0
            eof = True
        else:
            assert kind in (3, 5)
    assert eof and decoded == binary and min(written) == 0


def main():
    root = Path(__file__).resolve().parents[3]
    evidence = root / 'build/janus-injection-latency-20261017'
    build = root / 'build/km002-fw'
    obj = build / 'obj'
    release = evidence / 'release-v1.14'
    release.mkdir(exist_ok=True)
    desktop = Path('C:/Users/Administrator/Desktop')
    app = root / 'build/Apotheosis/Apotheosis.exe'
    assert '0x0114u' in (root / 'Janus/firmware/User/app_cfg.h').read_text(encoding='utf-8')
    sources = {}
    for source in (root / 'Janus/firmware/User').iterdir():
        if source.suffix in ('.c', '.h'):
            assert source.read_bytes() == (build / 'User' / source.name).read_bytes()
            sources[str(source.relative_to(root))] = sha(source)
    for source in (root / 'build/janus-clone-upgrade-20261017/repro-usb-v112').iterdir():
        if source.is_file():
            assert source.read_bytes() == (build / 'usb' / source.name).read_bytes()
    assert not check(obj / 'km002.elf')
    native = (evidence / 'native-final.txt').read_text(encoding='utf-8', errors='replace')
    assert '100% tests passed out of 25' in native
    assert '3260 checks, 0 failures' in (evidence / 'ep0.txt').read_text(encoding='utf-8')
    assert 'FAIL: ready auxiliary traffic delayed injection at tick 0' in (evidence / 'clone-stream-before.txt').read_text(encoding='utf-8')
    assert '100 injected moves and ready auxiliary reports both leave on their first tick' in (evidence / 'clone-stream-after.txt').read_text(encoding='utf-8')
    cross = (evidence / 'cross.txt').read_text(encoding='utf-8')
    assert 'error:' not in cross and '=== 产物' in cross and 'WCH GCC15' in cross
    ram = int(re.search(r'RAM:\s+(\d+) B', cross)[1])
    app_build = (evidence / 'app-build-final.txt').read_text(encoding='utf-8', errors='replace')
    assert 'Linking CXX executable' in app_build and 'janus_transport.cpp.obj' in app_build
    assert app.is_file()
    timings = {}
    for name in ('host-before', 'host-after', 'host-before-repeat', 'host-after-repeat'):
        result = json.loads((evidence / (name + '.json')).read_text(encoding='utf-8'))
        assert result['passed'] and result['fw'] == 0x113 and result['unit'] == 'us'
        assert not result['send_errors'] and not result['query_errors'] and not result['crc_errors']
        for metric in ('send_frame', 'query_round_trip'):
            assert result[metric]['count'] == len(result[metric]['samples']) == 200
        timings[name] = {k: {field: value for field, value in result[k].items() if field != 'samples'}
                         for k in ('send_frame', 'query_round_trip')}
    for name in ('host-before', 'host-before-repeat'):
        assert timings[name]['send_frame']['p99'] > 50000
    for name in ('host-after', 'host-after-repeat'):
        assert timings[name]['send_frame']['p99'] < 1000
    compatibility = json.loads((evidence / 'host-compatibility.json').read_text(encoding='utf-8'))
    assert compatibility['passed'] and compatibility['stats_replies'] == 100
    final = json.loads((evidence / 'final-board-status.json').read_text(encoding='utf-8'))
    assert final['version'] == '0x113' and final['mode'] == 0
    assert final['stats']['enum'] == 1 and final['stats']['host'] == 3 and final['stats']['pad'] == 0
    assert final['stats']['inj_sent'] == 0 and final['stats']['rx_eth'] == 0
    assert final['stats']['drops'] == 0 and final['stats']['crc_err'] == 20
    binary = (obj / 'km002.bin').read_bytes()
    for name, alias in (('km002.hex', 0), ('km002_0x08000000.hex', 0x08000000)):
        validate_hex(obj / name, binary, alias)
    for name in ('km002.hex', 'km002_0x08000000.hex', 'km002.bin', 'km002.elf', 'km002.map'):
        shutil.copy2(obj / name, release / name)
    firmware = desktop / 'Janus-v1.14-注入调度优化.hex'
    shutil.copy2(obj / 'km002.hex', firmware)
    assert sha(firmware) == sha(obj / 'km002.hex')
    generated = datetime.now(timezone(timedelta(hours=8))).isoformat()
    host_sources = {}
    for source in (root / 'Janus/host').rglob('*'):
        if source.is_file():
            host_sources[str(source.relative_to(root))] = sha(source)
    validation = dict(firmware_version='1.14', generated=generated,
                      board_measured_version='1.13', firmware_board_status='not flashed; output scheduler requires board verification',
                      native_suites=25, ep0_checks=3260, irq_vectors=10,
                      flash_bytes=len(binary), ram_bytes=ram, stack_bytes=4096,
                      firmware_sha256=sha(firmware), firmware_sources=sources, host_sources=host_sources,
                      app=str(app), app_sha256=sha(app), timing_unit='us', timings=timings,
                      scope='host send call and query RTT; not complete action latency',
                      final_board_status=final, network_test='not run; cable unavailable',
                      docs=['https://learn.microsoft.com/en-us/windows/win32/devio/overlapped-operations',
                            'https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-commtimeouts'])
    report = f'''Janus 注入链路延迟优化 / v1.14 固件交付
生成时间：{generated}（北京时间）

重点结果
主要瓶颈在 Windows 上位机串口读写。本轮已经更新并重新编译上位机，
同一块 v1.13 板子上可测到收益；这一部分不要求刷入 v1.14 才能使用。
另生成 v1.14 固件，修复辅助接口报文让鼠标注入长期排队的问题。
v1.14 尚未刷入，固件侧只有本地回归与构建验证，仍需上板复验。

同板、同端口、同波特率的实际对比
接线：COM13，6,000,000 baud；实际板子始终 v1.13，性能模式，克隆 249A:5C2F。
顺序：旧上位机库 → 新库 → 归档旧库 → 新库。
每轮 200 次短只读帧发送、200 次版本查询；没有发送移动、点击或键盘注入。

                         旧第 1 轮 / 旧第 2 轮       新第 1 轮 / 新第 2 轮
发送函数 P50（毫秒）      15.3025 / 0.2965            0.1146 / 0.1153
发送函数 P99（毫秒）      124.1770 / 92.9271          0.2459 / 0.2271
查询往返 P50（毫秒）      31.0602 / 30.3073           1.6530 / 1.6577
查询往返 P99（毫秒）      139.4627 / 124.5803         1.7646 / 1.7803

四轮均无发送失败、查询失败或解析 CRC 错误。旧版中位值波动明显，
不能只取第一轮中位值宣称固定倍率提升；新版两轮的长等待明显减少。
本测试从 JanusConnection::sendFrame 或 queryVersion 调用前开始计时，
不包含应用位移工作线程唤醒、被控机 HID 处理、目标应用/游戏和显示帧。
发送完成也不等同于鼠标动作已经生效；本轮未量出端到端实际动作延迟。

具体修改
1. 上位机串口使用 FILE_FLAG_OVERLAPPED，收发各用独立的手动复位事件。
   持续接收不会再把小发送串行排在同一同步句柄的读操作后面。
   收发分别等待自己的操作完成，保持缓冲区与 OVERLAPPED 生命周期完整。
2. 接收超时改为“已有字节立即返回，否则等首字节”的 Windows 配置，
   小回复不再等到大缓冲区请求的总超时。发送不等协议 ACK，不新增传输层队列。
   应用原有的串口位移工作线程/最新位移槽保留，故障时的 USB 写等待仍由它隔离。
3. v1.14 将鼠标端点和辅助端点的发送机会分开，每拍各最多服务一份，
   避免连续辅助流量在鼠标端点空闲时仍压住注入。各端点 FIFO、原始辅助字段、
   鼠标端点忙时保留、提交失败回滚、轨迹细分节奏以及克隆描述符保持。

验证与限制
- 旧固件调度实现运行新增用例，在第 0 拍复现注入被辅助报文延后。
- 新实现连续 100 拍的注入与辅助报文都在第一拍提交；鼠标忙、失败重试、
  各端点顺序和空闲不重放等检查通过。此处为本地测试，不是板上注入实测。
- 25 组 CTest 全部通过；真实控制端点 3,260 项检查通过。
- 新上位机库在当前板子上 100/100 次统计查询、初始异步按键状态通过。
- WCH GCC15 交叉编译、10 个强中断向量、两种地址 HEX 校验及 HEX/BIN 一致性通过。
- 新固件 FLASH {len(binary):,} 字节；RAM {ram:,} 字节（含 4,096 字节保留栈）。
- 本轮没有 UI 操作、自动刷机、保存/重置配置或重启命令；没有网线，UDP 未测试。
- 当前实机最终仍为 v1.13，性能模式、8K 档配置、键鼠均放行、USB 已枚举、
  两个来源设备在线、故障码 0、丢弃 0。累计 CRC 20 来自此前坏帧测试，本轮未增加。
- 透传模式下当前接收器无法合并另插键盘的限制仍在；厂商私有功能未全面验收。
- 8K 是输出配置，不代表已验证端到端持续 8K 或亚毫秒动作生效。

使用当前交付
更新后的上位机：{app}
SHA256：{sha(app)}
应从原运行目录使用，依赖库已随本次构建部署；无需复制单个 EXE 到别处。
本轮没有启动应用；下次由用户启动或重开这个程序时使用新代码。
上位机串口优化兼容当前 v1.13；如果使用外部程序或 Python 直接发包，
外部程序不会因为更新 Apotheosis 而自动获得这项发送端优化。

集中固件：{firmware}
SHA256：{sha(firmware)}
等方便时再统一刷入 v1.14；没有要求立即刷，也没有把未刷固件写成实机通过。
此前 v1.13 文件和报告保留。

证据：{evidence}
归档：{release}
Windows 接口依据：
https://learn.microsoft.com/en-us/windows/win32/devio/overlapped-operations
https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-commtimeouts
工作区修改未提交或推送。
'''
    (release / 'validation.json').write_text(json.dumps(validation, ensure_ascii=False, indent=2), encoding='utf-8')
    (release / '说明.txt').write_text(report, encoding='utf-8-sig')
    report_path = desktop / 'Janus-v1.14-注入链路优化报告.txt'
    report_path.write_text(report, encoding='utf-8-sig')
    with ZipFile(release / 'Janus-v1.14-source.zip', 'w', ZIP_DEFLATED) as archive:
        for directory in ('User', 'usb', 'eth', 'SRC', 'Ld'):
            for source in sorted((build / directory).rglob('*')):
                if source.is_file():
                    archive.write(source, 'firmware-build/' + str(source.relative_to(build)))
        archive.write(build / 'tools/build.py', 'firmware-build/tools/build.py')
        for source in sorted((root / 'Janus').rglob('*')):
            if source.is_file() and source.suffix in ('.c', '.h', '.cpp', '.py', '.md', '.txt', '.ps1'):
                archive.write(source, 'repository/' + str(source.relative_to(root)))
        for source in (root / 'Apotheosis/src/mouse').glob('janus_driver.*'):
            archive.write(source, 'repository/' + str(source.relative_to(root)))
        for name in ('validation.json', '说明.txt'):
            archive.write(release / name, name)
    evidence_hashes = {p.name: sha(p) for p in sorted(evidence.iterdir()) if p.is_file()}
    (release / 'evidence-sha256.json').write_text(json.dumps(evidence_hashes, indent=2), encoding='utf-8')
    print(json.dumps(dict(firmware=str(firmware), report=str(report_path), app=str(app),
                          firmware_sha256=sha(firmware), app_sha256=sha(app), board='v1.13 unchanged'), ensure_ascii=False))


if __name__ == '__main__':
    main()
