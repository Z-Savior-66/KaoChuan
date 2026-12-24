"""Validate and deliver v1.15; no device access, application launch or flashing."""
from datetime import datetime,timedelta,timezone
import json
from pathlib import Path
import re
import shutil
from zipfile import ZipFile,ZIP_DEFLATED
from check_irq_vectors import check,REQUIRED
from release_injection_latency import sha,validate_hex


def main():
    root=Path(__file__).resolve().parents[3]
    evidence=root/'build/janus-latency-detail-20261017'
    release=evidence/'release-v1.15';release.mkdir(exist_ok=True)
    build=root/'build/km002-fw';obj=build/'obj';desktop=Path('C:/Users/Administrator/Desktop')
    app=root/'build/Apotheosis/Apotheosis.exe'
    config=(root/'Janus/firmware/User/app_cfg.h').read_text(encoding='utf-8')
    assert '0x0115u' in config and re.search(r'FW_API_VERSION\s+3u',config)
    firmware_sources={}
    for p in (root/'Janus/firmware/User').iterdir():
        if p.suffix in ('.c','.h'):
            assert p.read_bytes()==(build/'User'/p.name).read_bytes(),p
            firmware_sources[str(p.relative_to(root))]=sha(p)
    for p in (root/'build/janus-clone-upgrade-20261017/repro-usb-v112').iterdir():
        if p.is_file():assert p.read_bytes()==(build/'usb'/p.name).read_bytes(),p
    assert len(REQUIRED)==14 and not check(obj/'km002.elf')
    native=(evidence/'native-final.txt').read_text(encoding='utf-8',errors='replace')
    assert '100% tests passed out of 27' in native
    assert '19 checks, 0 failures' in (evidence/'fast-emit.txt').read_text(encoding='utf-8')
    assert '3260 checks, 0 failures' in (evidence/'ep0.txt').read_text(encoding='utf-8')
    assert 'stack send: 0 allocations' in (evidence/'fast-send.txt').read_text(encoding='utf-8')
    assert '0 bytes consumed; expected 4096' in (evidence/'serial-wrap-before.txt').read_text(encoding='utf-8')
    serial=(evidence/'serial-runtime.txt').read_text(encoding='utf-8')
    assert 'zero CNTR before/after TC' in serial and 'DMA overwrite during' in serial
    cross=(evidence/'cross-final.txt').read_text(encoding='utf-8')
    assert 'error:' not in cross and '=== 产物' in cross and 'WCH GCC15' in cross
    ram=int(re.search(r'RAM:\s+(\d+) B',cross)[1])
    app_build=(evidence/'app-build-final.txt').read_text(encoding='utf-8',errors='replace')
    assert 'Linking CXX executable' in app_build and 'janus_driver.cpp.obj' in app_build
    binary=(obj/'km002.bin').read_bytes()
    for name,alias in (('km002.hex',0),('km002_0x08000000.hex',0x08000000)):
        validate_hex(obj/name,binary,alias)
    for name in ('km002.hex','km002_0x08000000.hex','km002.bin','km002.elf','km002.map'):
        shutil.copy2(obj/name,release/name)
    host=json.loads((evidence/'host-compatibility.json').read_text(encoding='utf-8'))
    assert host['passed'] and host['stats_replies']==100 and host['fw']==0x113
    final=json.loads((evidence/'final-board-status.json').read_text(encoding='utf-8'))
    assert final['version']=='0x113' and final['api']==2 and final['mode']==0
    assert final['stats']['enum']==1 and final['stats']['host']==3 and not final['stats']['pad']
    assert final['stats']['inj_sent']==0 and final['stats']['rx_eth']==0 and final['stats']['drops']==0
    assert final['stats']['crc_err']==20
    perf=json.loads((evidence/'perf-support.json').read_text(encoding='utf-8'))
    assert perf['firmware']=='0x113' and not perf['supported']
    timings={}
    for name in ('host-v114','host-v115'):
        r=json.loads((evidence/(name+'.json')).read_text(encoding='utf-8'))
        assert r['passed'] and r['fw']==0x113 and not r['send_errors'] and not r['query_errors'] and not r['crc_errors']
        timings[name]={k:{a:b for a,b in r[k].items() if a!='samples'} for k in ('send_frame','query_round_trip')}
    files={}
    for folder in ('Janus/host','Apotheosis/src/mouse'):
        for p in (root/folder).iterdir():
            if p.suffix in ('.cpp','.h') and (folder=='Janus/host' or p.name in
              ('mouse.cpp','mouse.h','janus_driver.cpp','janus_driver.h','recent_events.h')):
                files[str(p.relative_to(root))]=sha(p)
    for p in (root/'Janus/host/janus').iterdir():
        if p.is_file():files[str(p.relative_to(root))]=sha(p)
    firmware=desktop/'Janus-v1.15-注入链路集中优化.hex'
    shutil.copy2(obj/'km002.hex',firmware);assert sha(firmware)==sha(obj/'km002.hex')
    generated=datetime.now(timezone(timedelta(hours=8))).isoformat()
    validation=dict(version='1.15',api=3,generated=generated,firmware_board_status='not flashed',
        measured_board='v1.13/API 2',board_evidence=final,native_suites=27,asan=True,
        fast_output_checks=19,ep0_checks=3260,irq_vectors=14,flash_bytes=len(binary),
        ram_bytes=ram,stack_reserved_bytes=4096,firmware_sha256=sha(firmware),
        app=str(app),app_sha256=sha(app),firmware_sources=firmware_sources,host_sources=files,
        host_timings_us=timings,network_test='not run: cable unavailable',
        full_action_latency='not measured; no desktop input was generated')
    report=f'''Janus v1.15 注入链路集中优化报告
生成时间：{generated}（北京时间）

交付与当前状态
v1.15 包含 v1.14 和本轮细节改进；无需先刷 v1.14，可以方便时一次刷入 v1.15。
上位机已重新编译，仍兼容现有 v1.13。
实际盒子最终返回 v1.13/API 2，性能模式、8K 档配置、克隆 249A:5C2F，
USB 已枚举、两个来源设备在线、故障码 0、丢弃 0。没有自动刷机或启动应用。
v1.15 固件尚未上板；编译和本地回归通过，不能写成板上验收完成。

本轮改动
1. 常用注入命令使用固定缓冲组包：移动、按钮、滚轮、键盘、原始鼠标帧等。
   保持协议、整帧发送、ACK-free 行为和原有 CRC 内容，减少动态内存分配。
   CRC 改用 16 项半字节表；常见字节对齐 HID 字段使用较短的读写路径。
2. 发送线程通知移到队列解锁后。反馈事件采用固定容量环，保留原来的最近 128 条，
   移出反馈锁后再准备返回 vector。增加线程/锁等待和驱动发送耗时字段。
   独立串口工作线程、最新位移槽、按钮优先级、取消和宏交接机制保留。
3. 性能模式下，普通注入命令处理完即可提前准备空闲 USB 端点。
   不覆盖在途报告；端点忙或提交失败时保留状态，由定时器继续重试。
   平滑、批量轨迹、静默点击和透传模式保留原节奏。8K 下只可能减少软件节拍等待，
   不保证任意情况下都省掉完整的 0.125 毫秒，更不等于整个鼠标动作在这个时间内生效。
4. 串口单次最多消费 256 字节，在主循环和 USB Host 轮询检查点穿插处理。
   UDP 单次最多处理两份排队数据报，保留后续报文和实际对端。
   没有把完整命令解析、Flash 或网络栈搬回中断。厂商枚举/重配置仍可能耗时较长。
5. RX DMA 增加圈数记录，修复恰好填满 4KB 时被误判为空的情况。
   处理 DMA 计数归零与 TC 发布先后、跨圈复制、复制期间覆盖，避免重复或读到被覆盖数据。
   覆盖时丢弃不可信积压、清解析残片并释放注入，避免漏掉释放后长时间保持；真实输入保留。
6. 串口 TX 使用分段 DMA，减少逐字节中断。活动段完成前不释放环形缓冲空间；
   容量不足整帧拒绝。保留 CTS/RTS；DMA 错误停止对应通道并记录，避免错误中断反复触发。
7. 原始鼠标绝对按键与按钮接口同步缓存；按钮状态修改和相应帧发送按同一把锁排序。
   断连、空闲保护和注入保护更新缓存代次，避免下一条按钮命令把旧按键重新带回按下。
   键盘保护时保留仍有效的鼠标按键状态。
8. API 升为 3，新增只读 GET_PERF 0x52 / RESP_PERF 0x8B，查询内部轮询间隔、
   提前服务耗时、DMA 完成量和 RX 丢弃计数。旧命令/响应保持。
   最大值按本次启动累计，包含插拔、枚举和配置阶段；不是端到端动作延迟。
9. 保留 v1.14 的鼠标/辅助接口分别服务，避免持续辅助流量把鼠标注入一直压住。
   本轮没有修改克隆描述符、VID/PID、接口数量、字符串或两种模式的身份策略。

真实覆盖与测试证据
- 27 组 CTest 全部通过；相关缓冲/描述符目标使用 AddressSanitizer。
- 固定缓冲发送检查：10,000 次 vector 路径记录 50,000 次分配，固定缓冲路径为 0。
  此项使用内存传输，验证的是组包/调用开销，不包含 USB 驱动、板子或鼠标动作。
- 从归档旧源码提取实际 rx_drain：满圈后消费 0 字节（应为 4,096），本地复现失败。
  修复后实际 link_serial.c 通过满圈/跨圈/零计数/复制中覆盖、TX 满队列与回卷、DMA 错误测试。
- 从当前 dev_hid.c 提取实际早发函数，与真实状态、输出、克隆模块联测：19 项检查通过。
  覆盖立即准备、忙/失败保留、定时重试、批量/平滑/静默/透传不早发及克隆原始字段。
- 原实际控制端点 3,260 项检查通过，保留 v1.13 的透传描述符修复路径。
- 新上位机库在实际 v1.13 板子上 100/100 次查询通过，并收到初始异步按键状态。
- 同板各 200 次短只读发送：v1.14 库 P50/P99 为 0.1037/0.1820 ms，
  v1.15 库为 0.0911/0.1807 ms；查询往返仍约 1.65 ms。
  单轮对比不足以证明进一步的线缆延迟收益，这些也不是实际注入生效延迟。
- WCH GCC15 编译、14 个强中断向量、两种地址 HEX 校验和 HEX/BIN 内容比较通过。
- 新固件 FLASH {len(binary):,} 字节；RAM {ram:,} 字节（含 4,096 字节保留栈）。
- 旧版板子查询诊断时先读 API，正确报告不支持，没有向旧版发送新诊断命令。

边界与后续上板复验
完整“应用发出到被控机动作生效”尚未测量。用户禁止 UI 操作，本轮也没有向桌面注入
移动、点击、按键或滚轮；固件内注入场景均使用本地模拟 I/O。
没有网线，UDP 只有本地回归，不算本版网口实测。
本版早发、DMA、中断与持续负载稳定性仍需刷入后的实际验证，尤其是双串口/USB/网口并发。
串口驱动故障时写入仍可能等待，保留工作线程隔离；不宣称全链路硬实时或长期稳定性完成。
当前接收器在透传模式下不能合并另插键盘的限制仍在；厂商私有功能也未全面验收。
本轮没有 Flash 保存/重置或重启命令。当前累计 CRC 20 来自此前坏帧测试，本轮未新增。
所有本轮后台串口测试已结束；没有遗留长时间观察任务。

文件
上位机：{app}
SHA256：{sha(app)}
从原运行目录使用，依赖库已部署。下次由用户启动或重开程序时使用新代码。
如果使用外部程序发包，外部程序不会自动获得 Apotheosis 的发送端改进。

集中固件：{firmware}
SHA256：{sha(firmware)}
本轮证据：{evidence}
源码与构建归档：{release}
只读诊断：python Janus/firmware/tools/read_perf.py --serial COM13 --output perf.json
工作区修改未提交或推送；旧固件、报告和本轮修改前的源码/应用备份保留。
'''
    validation_path=release/'validation.json';validation_path.write_text(json.dumps(validation,ensure_ascii=False,indent=2),encoding='utf-8')
    report_path=desktop/'Janus-v1.15-细节优化报告.txt';report_path.write_text(report,encoding='utf-8-sig')
    (release/'说明.txt').write_text(report,encoding='utf-8-sig')
    with ZipFile(release/'Janus-v1.15-source.zip','w',ZIP_DEFLATED) as z:
        for folder in ('User','usb','eth','SRC','Ld'):
            for p in sorted((build/folder).rglob('*')):
                if p.is_file():z.write(p,'firmware-build/'+str(p.relative_to(build)))
        z.write(build/'tools/build.py','firmware-build/tools/build.py')
        for p in sorted((root/'Janus').rglob('*')):
            if p.is_file() and p.suffix in ('.c','.h','.cpp','.py','.md','.txt','.ps1'):
                z.write(p,'repository/'+str(p.relative_to(root)))
        for name in files:
            if name.startswith('Apotheosis/'):
                z.write(root/name,'repository/'+name)
        for name in ('validation.json','说明.txt'):z.write(release/name,name)
    with ZipFile(release/'Janus-v1.15-source.zip') as z:
        assert len(z.namelist())==len(set(z.namelist())), 'duplicate archive entries'
        assert z.testzip() is None
    hashes={p.name:sha(p) for p in sorted(evidence.iterdir()) if p.is_file()}
    (release/'evidence-sha256.json').write_text(json.dumps(hashes,indent=2),encoding='utf-8')
    print(json.dumps(dict(firmware=str(firmware),report=str(report_path),app=str(app),
        firmware_sha256=sha(firmware),app_sha256=sha(app),board='v1.13; v1.15 not flashed'),ensure_ascii=False))


if __name__=='__main__':main()
