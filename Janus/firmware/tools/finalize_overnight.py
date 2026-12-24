#!/usr/bin/env python3
"""Audit existing deadline jobs, verify delivery, and write an evidence report."""
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import shutil
import sys
from check_irq_vectors import check

root=Path(__file__).resolve().parents[3]
build=root/'build/km002-fw'
obj=build/'obj'
desktop=Path.home()/'Desktop'
deadline=datetime.fromisoformat('2026-10-17T08:00:00+08:00').timestamp()
assert datetime.now(timezone.utc).timestamp()>=deadline,'Testing deadline has not arrived'
statuses=[]
for name in ('soak-20261017-0800','soak-20261017-0800-part2'):
    status=json.loads((build/name/'status.json').read_text(encoding='utf-8'))
    assert status['terminal'],f'{name} still running'
    assert status['reason']==('deadline' if name.endswith('part2') else 'stop_request')
    statuses.append(status)
assert not any(s['anomalies'] for s in statuses),'Review serial anomalies before delivering'
fuzzdir=build/'fuzz-20261017-0800-part2'
fuzzlines=(fuzzdir/'stdout.jsonl').read_text(encoding='utf-8').splitlines()
fuzz=json.loads(fuzzlines[-1])
assert fuzz['terminal'] and fuzz['reason']=='deadline','Fuzz did not complete normally'
assert not (fuzzdir/'stderr.txt').read_text(encoding='utf-8').strip(),'Fuzz diagnostics need review'
manifest=json.loads((fuzzdir/'manifest.json').read_text(encoding='utf-8-sig'))
for source in manifest['sources']:
    assert hashlib.sha256(Path(source['Path']).read_bytes()).hexdigest().upper()==source['Hash']
sources={}
for source in sorted((root/'Janus/firmware/User').iterdir()):
    if source.suffix not in ('.c','.h'):continue
    data=source.read_bytes()
    assert data==(build/'User'/source.name).read_bytes(),f'Unsynced source: {source}'
    sources[source.name]=hashlib.sha256(data).hexdigest()
assert not check(obj/'km002.elf'),'Interrupt vector audit failed'
binary=(obj/'km002.bin').read_bytes()
image=bytearray(len(binary));base=0;written=set()
for line in (obj/'km002.hex').read_text().splitlines():
    assert line.startswith(':')
    record=bytes.fromhex(line[1:]);assert sum(record)%256==0 and record[0]+5==len(record)
    count=record[0];offset=int.from_bytes(record[1:3],'big');kind=record[3];payload=record[4:-1]
    if kind==4:base=int.from_bytes(payload,'big')<<16
    elif kind==2:base=int.from_bytes(payload,'big')<<4
    elif kind==0:
        address=base+offset
        assert address+count<=len(binary),'Unexpected HEX load address'
        assert not any(i in written for i in range(address,address+count)),'Overlapping HEX data'
        image[address:address+count]=payload;written.update(range(address,address+count))
assert min(written)==0 and image==binary,'HEX/BIN mismatch'
sha=hashlib.sha256((obj/'km002.hex').read_bytes()).hexdigest().upper()
native=(root/'build/workspace-janus/Testing/Temporary/LastTest.log').read_text(encoding='utf-8',errors='replace')
assert native.count('Test Passed.')==15,'Expected 15 passing native suites'
result={'firmware_version':'1.09','hardware_version_under_test':'1.06',
        'generated_utc':datetime.now(timezone.utc).isoformat(),'hex_sha256':sha,
        'binary_bytes':len(binary),'ram_bytes':59996,'source_files':sources,
        'native_suites_passed':15,'irq_vectors_passed':10,'soak_runs':statuses,
        'fuzz_fixed_revision':fuzz,'fuzz_prior_revision_failure':
        '30088 cases, seed 0x2EEAB650: invalid Report ID produced inconsistent map; fixed and rerun',
        'hardware_validation_of_1_09':'pending user flash; no UI operations or injected desktop input'}
(obj/'v109-validation.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
artifact=obj/'km002-v1.09-overnight-fixes.hex'
shutil.copy2(obj/'km002.hex',artifact)
target=desktop/'Janus-v1.09-集中修复.hex'
shutil.copy2(artifact,target)
assert hashlib.sha256(target.read_bytes()).hexdigest().upper()==sha
queries=sum(v['replies'] for s in statuses for v in s['counts'].values())
hours=sum(s['elapsed_s'] for s in statuses)/3600
report=f'''Janus 夜间测试与集中修复报告
截止：2026-10-17 08:00（北京时间）

桌面固件：{target.name}
SHA256：{sha}
FLASH：{len(binary):,} 字节；RAM：59,996 字节。

实机结果（当前板上为 v1.06，不能写作 v1.09 上板验收）：
双串口累计观察约 {hours:.2f} 小时，收到 {queries:,} 条匹配回复。
查询超时、重复回复、串口读写错误、计数复位、USB 枚举变化均为 0。
中途为修复记录器计时和二进制/文本分离，正常轮换一次进程，原始证据均保留。
修订后的后台回复最长往返 {statuses[-1]['worst_rtt_s']*1000:.3f} ms；这不是鼠标输入延迟测量。
新增 25 秒运动采样窗口没有位移计数增长，不能声称复现或排除偶发卡顿。
此前有真实鼠标活动的 25 秒样本：2,499 条状态回复，真实位移事件增加 24,078，未复位或重枚举。

v1.09 包含 v1.08 全部集中修复：USB 端点忙时保留剩余位移、失败回滚、键盘释放重试、
串口去重入与粘包、网络 RX/TX 排队重试、1K/2K USB 间隔、屏蔽与配置/身份回读等。
今晚新增修复：
1. 不同按钮的定时点击分别到期；连续敲键的键码与修饰键分别释放，避免覆盖前一个计时。
2. 绝对按住与定时点击/敲键分别管理，定时到期不再误释放仍被绝对命令按住的状态。
3. 持续点击不会绕过其他绝对鼠标按键的最长按住保护；键盘资源不足返回 BUSY。
4. 32 位 HID 字段跨字节时使用足够宽的取值容器；拒绝非法位宽和超出报表范围的合成字段。
5. 拒绝非法 Report ID、截断描述符和位长溢出；保留完整 Usage Page，正确跳过长项。
6. 克隆模块的字符串索引增加边界检查，修复内存检查工具实际捕捉的越界读取。

软件验证：15 组 CTest 通过；26 万组独立 HID 位提取校验通过；
修复后 AddressSanitizer 随机测试 {fuzz['cases']:,} 轮正常到截止时间；
实际交付 ELF 的 10 个中断向量检查通过，43 个应用源文件/头文件与构建输入一致，
HEX 行校验、零基地址、HEX/BIN 比较通过。旧代码失败记录已保留。

限制与下一次上板复验：
新版未自动烧录。刷入 v1.09 后仍需复验偶发停顿、具体无线鼠标兼容性、UDP 实机收发、
1K/2K 速率及实际键鼠释放/屏蔽效果。完整设备描述符克隆尚未接通，请求明确返回不支持。
本次未操作电脑界面，也未向桌面注入非零鼠标、键盘、滚轮动作。
主机库收帧修复需重新编译主机程序；刷固件不会更新现有 Apotheosis 可执行程序。

证据清单：{obj/'v109-validation.json'}
串口原始数据：{build/'soak-20261017-0800-part2'}
随机测试记录：{fuzzdir}
'''
(desktop/'Janus-v1.09-测试结果.txt').write_text(report,encoding='utf-8-sig')
doc=root/'Janus/firmware/docs/08-实机构建与烧录实况.md'
with doc.open('a',encoding='utf-8') as out:
    out.write('\n\n## 18. 2026-10-17 夜间测试与 v1.09\n\n'+report+'\n')
print(json.dumps({'queries':queries,'hours':hours,'fuzz_cases':fuzz['cases'],
                  'hex_sha256':sha,'desktop_hex':str(target),'report':str(desktop/'Janus-v1.09-测试结果.txt')},ensure_ascii=False))
