"""Archive v1.13 with the v1.12 serial-only board evidence and honest status."""
from datetime import datetime, timezone, timedelta
import json
from pathlib import Path
import re
import shutil
from zipfile import ZipFile, ZIP_DEFLATED
from check_irq_vectors import check
from release_functional import sha


def main():
    root=Path(__file__).resolve().parents[3]
    base=root/'build/janus-clone-upgrade-20261017'
    evidence=base/'v113';board=base/'v112/board-check-110833'
    build=root/'build/km002-fw';obj=build/'obj';out=base/'release-v1.13'
    out.mkdir(exist_ok=True)
    assert '0x0113u' in (root/'Janus/firmware/User/app_cfg.h').read_text(encoding='utf-8')
    sources={}
    for p in (root/'Janus/firmware/User').iterdir():
        if p.suffix in ('.c','.h'):
            assert p.read_bytes()==(build/'User'/p.name).read_bytes(),p
            sources[str(p.relative_to(root))]=sha(p)
    vendor={}
    for p in (base/'repro-usb-v112').iterdir():
        if p.is_file():
            assert p.read_bytes()==(build/'usb'/p.name).read_bytes(),p
            vendor[p.name]=sha(p)
    assert not check(obj/'km002.elf')
    native=(root/'build/workspace-janus/Testing/Temporary/LastTest.log').read_text(encoding='utf-8',errors='replace')
    assert native.count('Test Passed.')==25 and 'Test Failed.' not in native
    assert '3260 checks, 0 failures' in (evidence/'ep0-after.txt').read_text(encoding='utf-8')
    assert '52 failures' in (evidence/'ep0-before.txt').read_text(encoding='utf-8')
    cross=(evidence/'cross-final.txt').read_text(encoding='utf-8')
    assert 'error:' not in cross and '=== 产物' in cross
    ram=int(re.search(r'RAM:\s+(\d+) B',cross)[1])
    binary=(obj/'km002.bin').read_bytes()
    for name,alias in (('km002.hex',0),('km002_0x08000000.hex',0x08000000)):
        decoded=bytearray(len(binary));written=set();upper=0
        for line in (obj/name).read_text().splitlines():
            assert line.startswith(':')
            r=bytes.fromhex(line[1:]);assert sum(r)%256==0 and len(r)==r[0]+5
            if r[3]==4:upper=int.from_bytes(r[4:-1],'big')<<16
            elif r[3]==2:upper=int.from_bytes(r[4:-1],'big')<<4
            elif r[3]==0:
                address=upper+int.from_bytes(r[1:3],'big')-alias;n=r[0]
                assert 0<=address and address+n<=len(decoded)
                assert not written.intersection(range(address,address+n))
                decoded[address:address+n]=r[4:-1];written.update(range(address,address+n))
        assert decoded==binary and min(written)==0
    protocol={}
    for name in ('serial-control','serial-aux'):
        result=json.loads((board/(name+'.json')).read_text(encoding='utf-8-sig'))
        assert result['results'] and all(r['passed'] for r in result['results'])
        protocol[name]=len(result['results'])
    cfg=json.loads((board/'configuration-other.json').read_text(encoding='utf-8'))
    assert not cfg['error'] and cfg['aux_error'] is None and all(r['passed'] for r in cfg['results'])
    mode=json.loads((board/'configuration.json').read_text(encoding='utf-8'))
    assert mode['error'] and 'usb enum timeout mode=1' in mode['aux_logs']
    assert 'usb last setup 80 06 00 01 00 00 40 00' in mode['aux_logs']
    load=json.loads((board/'concurrent-serial.json').read_text(encoding='utf-8'))
    assert set(load['counts'])=={'COM13','COM12'} and not load['errors']
    assert all(c['sent']==1440 and c['replied']==1440 for c in load['counts'].values())
    headers=json.loads((board/'usb-headers.compact.json').read_text(encoding='utf-8'))
    partial=[r for r in headers if r['data'].get('fid_URB_Setup_wValue')=='0x100'
             and r['data'].get('fid_URB_TransferBufferLength')=='0x8'
             and r['data'].get('fid_URB_Hdr_Status')=='0xC0010000']
    assert partial,'Missing first 8-byte partial device-descriptor read evidence'
    final=json.loads((board/'final-status.json').read_text(encoding='utf-8'))
    assert final['version']=='0x112' and final['mode']==0 and final['vid']=='249A' and final['pid']=='5C2F'
    assert final['stats']['rate']==3 and final['stats']['pass']==0 and final['stats']['enum']==1 and final['stats']['host']==3 and not final['stats']['pad']
    host=json.loads((board/'host-link.json').read_text(encoding='utf-8-sig'));assert host['passed'] and host['fw']==0x112
    for name in ('km002.hex','km002_0x08000000.hex','km002.bin','km002.elf','km002.map'):
        shutil.copy2(obj/name,out/name)
    desktop=Path.home()/'Desktop'
    firmware=desktop/'Janus-v1.13-透传续传修复.hex'
    shutil.copy2(obj/'km002.hex',firmware);assert sha(firmware)==sha(obj/'km002.hex')
    generated=datetime.now(timezone(timedelta(hours=8))).isoformat()
    validation=dict(version='1.13',generated=generated,board_version='1.12',board_test_status='not flashed; passthrough verification pending',
                    native_suites=25,actual_ep0_bridge_checks=3260,irq_vectors=10,flash_bytes=len(binary),ram_bytes=ram,
                    stack_bytes=4096,hex_sha256=sha(firmware),sources=sources,vendor=vendor,
                    serial_protocol_cases=protocol,board_evidence=str(board),serial_load_counts=load['counts'],
                    network_test='skipped: user has no Ethernet cable connected',final_board_status=final)
    (out/'validation.json').write_text(json.dumps(validation,ensure_ascii=False,indent=2),encoding='utf-8')
    report=f'''Janus v1.12 上板复验 / v1.13 续传修复说明
生成时间：{generated}（北京时间）

当前设备与版本
本轮实际盒子固件为 v1.12，已从串口确认；以下实机结果均属于 v1.12。
v1.13 已生成，尚未刷入。透传模式能否恢复正常，必须刷入后再实际确认。
最终状态：性能模式，8K 档配置，键鼠均透传，克隆 249A:5C2F，USB 已枚举，故障码 0。
网络：按用户说明，本轮未连接网线，未打开 UDP 测试通道、未发送网口测试流量。
此前 v1.11 的 UDP 结果不算 v1.12 或 v1.13 的网口验收。

v1.12 实机通过
- 两路串口各 {protocol['serial-control']} / {protocol['serial-aux']} 项协议检查全部通过：
  ACK/NAK、碎片/合帧、噪声恢复、CRC 拒绝、统计、API/模式、按键来源和拒绝记录。
- 两路各 1,024 条批量查询全部匹配，无重复；各 256 个键码查询通过。
- 上版七类缺参数命令，现在全部返回 NAK(BAD_LEN)，不再错误报告成功。
- 关闭克隆的事件现在为 0，和 Windows 实际识别的本地身份一致；重新开启恢复鼠标身份。
- 四种输入放行配置可回读并恢复；四档性能模式端点间隔实际为 4/3/2/1，回读一致。
- 空注入下的静默保护事件、保护后第一条命令、订阅初始鼠标/键盘/故障/克隆状态通过。
- COM13 与 COM12 在 1M/3M/6M 波特率均能查询，最终恢复 6M。
- 双串口并发 {load['seconds']:.1f} 秒，每路 1,440 次、合计 2,880 次查询全部匹配；
  无超时、串链、计数复位或新增 CRC/丢弃计数。
- 实际 C++ 上位机连接库 100/100 次统计查询成功，并收到初始按键状态，解析 CRC 错误为 0。
- Windows 仍解析到 16 位相对 X/Y、独立 8 位滚轮，以及原辅助接口和新增键盘接口。

仍未通过：透传枚举
切到透传模式时，USB 的第一份设备描述符读取无法完成，恢复性能模式后即可正常枚举。
本轮连续保存了 UART 和 Windows USBHUB3/UCX 驱动日志；UCX 的控制请求记录显示：
先请求设备描述符 64 字节，收到了开头 8 字节，约 5 秒后取消/超时；后续读取也未正常完成。
UART 同时记录 mode=1、来源全速、地址仍为 0、最近请求为 80 06 00 01 00 00 40 00。
这些是控制读取失败的证据，不把它算成 MCU 重启，也没有把透传写成通过。

v1.13 针对该问题的修改
1. 设备、配置、HID 和报表描述符读取，统一走已有的控制传输状态机。
   原来这些缓存描述符绕过状态机，仍用厂商高速演示代码续传。
2. 用软件明确维护 DATA1/DATA0 顺序、逐包发送、短包/ZLP 和状态 OUT；
   新 SETUP、中途停止读取、复位和来源变化仍能取消旧事务。
3. 性能模式自有序列号使用相同的缓存读取路径；新加键盘的描述符本地读取也走该路径。
   原厂字符串、BOS 及 HID/厂商代理请求仍走真实设备；透传下的 qualifier/other-speed 请求
   交由来源设备响应或拒绝，不再直接返回演示设备的那份数据。
4. 补充一次性枚举失败日志中的 EP0 包长、收发状态、发送长度及状态机阶段。
   日志仍在主循环输出，USB 中断只记录固定字段。
上述修改未改变当前板子的程序，不能据此宣称实机透传问题已完全解决。

v1.13 本地验证与交付
- 从实际 dev_hid.c 抽取执行控制端点函数，与真实 clone_control.c 联合运行模拟寄存器测试：
  3,260 项检查通过，涵盖 8/16/32/64 字节包长、18 字节设备描述符、配置头/完整配置、
  512 字节报表、需要/不需要 ZLP、DATA 序列、状态 OUT、早停、新 SETUP 覆盖、
  缺失接口/非法索引拒绝、非缓存请求代理以及新增键盘接口。
  用归档 v1.12 的 dev_hid.c 运行相同接线要求时有 52 项失败，证明旧路径未接入。
- 25 组既有本地回归全部通过，WCH GCC15 交叉编译成功，10 个中断向量检查通过。
- 两种地址的 HEX 校验和、范围及内容均与 BIN 一致；桌面副本 SHA256 一致。
- FLASH {len(binary):,} 字节，RAM {ram:,} 字节（含 4,096 字节保留栈）。
- 固件：{firmware}
- SHA256：{sha(firmware)}

边界与待验证
- v1.13 上板后，优先复测透传枚举和两种模式反复切换，其次补网口。
- 按用户要求，本轮没有通过 UI 验证，也没有向电脑注入移动、点击或按键动作；
  此类动作仍只有本地状态/报表测试覆盖，不能等同实机动作验收。
- 没有自动刷机、保存/重置 Flash 或发送重启命令；测试结束已关闭本次串口与 ETW 会话。
- 协议检查主动发送坏帧/噪声，累计 CRC 计数上升属于预期；合法帧并发阶段未继续增长。
- 性能模式的 8K 是配置与 USB 端点间隔验证，未证明真实输入端到端持续 8K。
- 厂商软件/私有写协议、鼠标固件更新、完整其他速度/休眠恢复和多设备组合未验收；
  原有配置/报表/控制容量及键盘合并限制保持，不能称为任意设备完整克隆。

证据
本轮 v1.12 实机记录：{board}
v1.13 构建与真实控制端点函数测试：{evidence}
验证清单：{out/'validation.json'}
完整构建源码：{out/'Janus-v1.13-firmware-source.zip'}
历史 v1.11/v1.12 文件保留，工作区修改未提交或推送。
'''
    report_path=desktop/'Janus-v1.13-验证报告.txt'
    report_path.write_text(report,encoding='utf-8-sig');(out/'说明.txt').write_text(report,encoding='utf-8-sig')
    with ZipFile(out/'Janus-v1.13-firmware-source.zip','w',ZIP_DEFLATED) as archive:
        for directory in ('User','usb','eth','SRC','Ld'):
            for p in sorted((build/directory).rglob('*')):
                if p.is_file():archive.write(p,p.relative_to(build))
        archive.write(build/'tools/build.py','tools/build.py')
        for p in sorted((root/'Janus/firmware/tools').glob('*.py')):archive.write(p,'acceptance-tools/'+p.name)
        for name in ('validation.json','说明.txt'):archive.write(out/name,name)
    print(json.dumps(dict(firmware=str(firmware),report=str(report_path),sha256=sha(firmware),
                          board='v1.12 performance clone',new_firmware_board_test='pending'),ensure_ascii=False))


if __name__=='__main__':main()
