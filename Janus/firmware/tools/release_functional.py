"""Verify and archive v1.12, preserving the distinction between board and native tests."""
from datetime import datetime
from pathlib import Path
import hashlib
import json
import re
import shutil
from zipfile import ZipFile, ZIP_DEFLATED
from check_irq_vectors import check


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    root=Path(__file__).resolve().parents[3]
    base=root/'build/janus-clone-upgrade-20261017'
    board=base/'v111/functional-check-01'
    evidence=base/'v112'
    build=root/'build/km002-fw'
    obj=build/'obj'
    release=base/'release-v1.12'
    release.mkdir(exist_ok=True)
    desktop=Path.home()/'Desktop'
    assert '0x0112u' in (root/'Janus/firmware/User/app_cfg.h').read_text(encoding='utf-8')
    inputs={}
    for source in (root/'Janus/firmware/User').iterdir():
        if source.suffix in ('.c','.h'):
            assert source.read_bytes()==(build/'User'/source.name).read_bytes(),source
            inputs[str(source.relative_to(root))]=sha(source)
    vendor={}
    for source in (base/'repro-usb-v112').iterdir():
        if source.is_file():
            assert source.read_bytes()==(build/'usb'/source.name).read_bytes(),source
            vendor[source.name]=sha(source)
    assert not check(obj/'km002.elf')
    native=(root/'build/workspace-janus/Testing/Temporary/LastTest.log').read_text(encoding='utf-8',errors='replace')
    assert native.count('Test Passed.')==25 and 'Test Failed.' not in native
    assert 'JANUS_FUZZ_ASAN:BOOL=ON' in (root/'build/workspace-janus/CMakeCache.txt').read_text(encoding='utf-8')
    assert '112 checks, 0 failures' in (board/'session-after.txt').read_text(encoding='utf-8')
    assert '40 failures' in (board/'session-before.txt').read_text(encoding='utf-8')
    cross=(evidence/'cross-final.txt').read_text(encoding='utf-8')
    assert 'error:' not in cross and '=== 产物' in cross
    ram=int(re.search(r'RAM:\s+(\d+) B',cross)[1])
    binary=(obj/'km002.bin').read_bytes()
    for name,alias in (('km002.hex',0),('km002_0x08000000.hex',0x08000000)):
        image=bytearray(len(binary));written=set();address_base=0
        for line in (obj/name).read_text().splitlines():
            assert line.startswith(':')
            record=bytes.fromhex(line[1:])
            assert sum(record)%256==0 and len(record)==record[0]+5
            n,kind=record[0],record[3]
            if kind==4:address_base=int.from_bytes(record[4:-1],'big')<<16
            elif kind==2:address_base=int.from_bytes(record[4:-1],'big')<<4
            elif kind==0:
                address=address_base+int.from_bytes(record[1:3],'big')-alias
                assert 0<=address and address+n<=len(image)
                assert not any(i in written for i in range(address,address+n))
                image[address:address+n]=record[4:-1];written.update(range(address,address+n))
        assert image==binary and min(written)==0
    protocol={name:json.loads((board/(name+'.json')).read_text(encoding='utf-8-sig'))
              for name in ('serial-control','serial-aux','udp')}
    expected={f'truncated_nak_{cmd:02x}' for cmd in (0x04,0x13,0x14,0x15,0x24,0x4b,0x4e)}
    for name,result in protocol.items():
        assert {r['name'] for r in result['results'] if not r['passed']}==expected,name
    concurrent=json.loads((board/'concurrent-links.json').read_text(encoding='utf-8'))
    assert not concurrent['errors']
    assert all(c['sent']==c['replied'] and c['sent']>0 for c in concurrent['counts'].values())
    configuration=json.loads((board/'configuration-other.json').read_text(encoding='utf-8'))
    assert {r['name'] for r in configuration['results'] if not r['passed']}=={'local_identity_clone_event'}
    assert configuration['observations']['work_modes_skipped']
    mode_failure=json.loads((board/'passthrough-repro.json').read_text(encoding='utf-8'))
    assert mode_failure['rows'] and all(not r['usb'] and r['api']=='020001' for r in mode_failure['rows'])
    final=json.loads((board/'final-status.json').read_text(encoding='utf-8'))
    assert final['version']=='0x111' and final['mode']==0 and final['vid']=='249A' and final['pid']=='5C2F'
    assert final['stats']['rate']==3 and final['stats']['pass']==0 and final['stats']['enum']==1 and final['stats']['pad']==0
    layouts=json.loads((board/'hid-layout.json').read_text(encoding='utf-8-sig'))
    mouse=next(x for x in layouts if x['usage_page']==1 and x['usage']==2)
    for usage,bits in ((48,16),(49,16),(56,8)):
        assert any(v['usage_page']==1 and v['usage_min']==usage and v['bits']==bits and not v['absolute'] for v in mouse['values'])
    host=json.loads((board/'host-link.json').read_text(encoding='utf-8-sig'))
    assert host['passed'] and host['stats_replies']==100
    for name in ('km002.hex','km002_0x08000000.hex','km002.bin','km002.elf','km002.map'):
        shutil.copy2(obj/name,release/name)
    firmware=desktop/'Janus-v1.12-功能验证修复.hex'
    shutil.copy2(obj/'km002.hex',firmware)
    assert sha(firmware)==sha(obj/'km002.hex')
    validation=dict(version='1.12',generated=datetime.now().astimezone().isoformat(),
                    board_firmware='1.11',new_firmware_board_status='not flashed; passthrough fix unverified on board',
                    native_suites=25,usb_session_checks=112,irq_vectors=10,asan_enabled=True,
                    firmware_bytes=len(binary),ram_bytes=ram,stack_bytes=4096,hex_sha256=sha(firmware),
                    source_sha256=inputs,vendor_sha256=vendor,
                    board_protocol={k:dict(passed=sum(r['passed'] for r in v['results']),
                                           failed=[r['name'] for r in v['results'] if not r['passed']]) for k,v in protocol.items()},
                    concurrent_seconds=concurrent['seconds'],concurrent_counts=concurrent['counts'],
                    final_board_status=final,board_evidence=str(board))
    (release/'validation.json').write_text(json.dumps(validation,ensure_ascii=False,indent=2),encoding='utf-8')
    sent=sum(c['sent'] for c in concurrent['counts'].values())
    report=f'''Janus v1.12 功能验证与修复报告
生成：{validation['generated']}
固件：{firmware}
SHA256：{sha(firmware)}

结论与版本边界
本轮实机运行的是 v1.11；下面实机结果都属于 v1.11。
v1.12 已编译并通过本地回归，但没有自动刷入，不能当作实机验收通过。
当前已恢复性能模式、8K 档、键鼠均透传、克隆身份 249A:5C2F、6M 串口。
透传模式枚举失败已复现两次，仍需 v1.12 上板复验；没有把此项写成通过。

本轮实际通过的后台硬件检查
1. COM13、COM12、UDP 三条链路分别完成 1,024 条合帧/DMA 环绕批量查询，
   共 3,072 条回复全部匹配，无重复；碎片、噪声恢复、CRC 拒绝、ACK/NAK、能力与统计响应通过。
2. 三条链路分别查询全部 256 个键码，共 768 个键码状态读取通过；
   鼠标按键来源、API v2、工作模式回读、拒绝记录与响应序号回显均通过。
3. 三路同时发送合法查询约 {concurrent['seconds']:.1f} 秒，共 {sent:,} 次发送、{sent:,} 次匹配回复；
   无超时、串链、计数复位或新增 CRC/丢弃计数，键鼠主机状态保持正常。
4. 实际上位机 C++ 串口库：100/100 次统计查询成功，收到初始按键订阅，解析 CRC 错误为 0。
5. 四种真实输入放行开关可设置并正确回读，随后恢复键鼠均透传。
   这是配置验证；没有用注入输入去操作电脑，也没有据此宣称各类输入动作已做实机端到端验收。
6. 性能模式 1K/2K/4K/8K 四档：Windows 实际 USB 鼠标与新增键盘端点的 bInterval
   依次为 4/3/2/1，高速连接；配置回读一致。未测量真实鼠标的端到端持续 8K。
7. 关闭克隆后 Windows 实际识别 1189:8890；重新启用后恢复 249A:5C2F 和四接口结构。
8. 默认来源鼠标名称可读：XCTECH / Wireless-Receiver。原辅助接口与新增键盘接口都能枚举。
   Windows HID 解析为 X/Y 各 16 位相对轴、独立 8 位滚轮，另有水平滚动字段；
   这证明当前描述符布局解析正确，没有替代实际手动移动的体验验证。
9. 空注入状态下，120ms 静默保护产生一次预期事件，保护后的第一条查询成功；恢复 500ms。
   新订阅收到鼠标、键盘、正常故障码和克隆开启初始值，随后恢复订阅关闭。
10. 两个串口在 1M、3M、6M 三个波特率均可查询握手，最终恢复 6M。

发现并集中修改的内容
A. 七类命令参数缺失却成功 ACK：原始鼠标帧、连点、连发、静默点击、多键组合、
   设置工作模式、查询单键。三个实机通道均复现。v1.12 在执行前返回正确的长度错误；
   增加按钮范围、组合键数量/动作、非法模式校验，并把预校验拒绝纳入诊断记录。
   无效模式保留当前模式，避免意外切换和重枚举。协议注释也按实际多键字段顺序修正。
B. 关闭克隆实际生效，但事件仍发“克隆开启”。实机已复现；v1.12 修正为关闭状态，
   增加检查事件广播内容的回归。
C. USB 软重连保留旧的已配置/已枚举标志和地址，切换时会先虚报已枚举再清零。
   v1.12 在断开/重新启用时清理枚举、地址、FIFO、中断挂起和控制请求长度；
   继续保留 Host 共用时钟。直接抽取实际生成的初始化函数，用模拟寄存器执行：
   旧代码 40 项失败，新代码 112 项检查全部通过。
D. 透传模式实际无法保持枚举：两次测试中串口能读到 mode=1、克隆成功，但 Windows 没有
   可用的来源设备，枚举状态降为 0；恢复性能模式后可用。C 项处理了已确定的相关残留问题，
   同时增加一次性的枚举超时诊断（速度/寄存器/最近 SETUP/复位次数），供下一次上板定位。
   是否完全解决 D 项尚无实机证据，不宣称已关闭。
E. 旧验收工具不识别新版查询响应末尾的序号回显，已适配并加三组工具自身回归。
   USB 探测工具可指定克隆 VID/PID，读取真实配置和字符串；新增 HID 布局与三路并发工具。

本地验证与交付校验
- 25 组本地回归全部通过；命令分发/状态映射组包含 1,930 个检查且零失败。
  覆盖位移/按键/滚轮合并、真实输入屏蔽、方向屏蔽、平滑、定时点击、连发、多键、
  卡键保护、配置持久化、克隆源选择、原始转发、控制代理/OUT 队列、USB 描述符与上位机连接。
  上述部分仅是本地执行，不冒充实机动作测试。关键边界模块保持 ASAN 开启。
- 112 项 USB 会话初始化检查通过，三组验收工具解析测试通过。
- 原始 WCH EVT 生成的 USB 补丁可重复执行，生成内容与实际构建一致。
- WCH GCC15 交叉编译成功，10 个启用/核心中断向量审核通过。
- 两种地址的 HEX 均通过记录校验和/边界校验，与 BIN 内容一致，桌面文件 SHA256 一致。
- FLASH {len(binary):,} 字节，RAM {ram:,} 字节（含 4,096 字节保留栈）。

异常记录的解释
- 协议验收故意发送了坏 CRC 与噪声，所以那一阶段 CRC 计数上升是预期；
  后面的合法帧并发阶段没有新增错误。
- 两段采样之间出现一次计数清零，用户随后明确确认期间有拔插、复位或烧录。
  本轮据此记录为有外部操作背景，不将该次清零当作自行复位的证据。
- 工作模式切换造成的 USB 重新枚举与 MCU 重启分开记录。

尚未完成的实机验收
- v1.12 的上述修复；特别是透传模式下全速来源的完整枚举。
- 鼠标注入位移、点击、组合键、屏蔽、平滑等在电脑上的实际动作结果：
  遵照不操作 UI 的要求，本轮用本地状态/报表测试验证，未给电脑发送这些动作。
- 厂商配置软件及私有协议的完整兼容、写配置/鼠标固件更新、休眠唤醒、
  多品牌设备热插拔、持续运动延迟、掉电保存恢复均未做本轮完整实机验收。
  原有配置/接口/端点容量限制仍适用；性能模式仍使用 Janus 自己的序列号。
- 测试期间没有保存/重置 Flash、重启命令、自动刷机、UI 操作或更改 Windows 网卡配置。

证据与源码
实机日志、逐帧收发和描述符：{board}
v1.12 编译与本地回归：{evidence}
验证清单：{release/'validation.json'}
构建源码归档：{release/'Janus-v1.12-firmware-source.zip'}
以前的 v1.11 固件保留；工作区修改未提交或推送。
'''
    report_path=desktop/'Janus-v1.12-功能验证报告.txt'
    report_path.write_text(report,encoding='utf-8-sig')
    (release/'说明.txt').write_text(report,encoding='utf-8-sig')
    with ZipFile(release/'Janus-v1.12-firmware-source.zip','w',ZIP_DEFLATED) as z:
        for directory in ('User','usb','eth','SRC','Ld'):
            for source in sorted((build/directory).rglob('*')):
                if source.is_file():z.write(source,source.relative_to(build))
        z.write(build/'tools/build.py','tools/build.py')
        for source in (root/'Janus/firmware/tools').glob('*.py'):
            z.write(source,'acceptance-tools/'+source.name)
        for name in ('validation.json','说明.txt'):
            z.write(release/name,name)
    print(json.dumps(dict(firmware=str(firmware),report=str(report_path),sha256=sha(firmware),
                          flash=len(binary),ram=ram,board_version='1.11',new_firmware_board_test='pending'),ensure_ascii=False))


if __name__=='__main__':main()
