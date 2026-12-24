"""Verify the clone release and copy the reviewed firmware/report to Desktop.

Does not open applications, access the board, flash firmware or generate input.
"""
from datetime import datetime
import argparse
from pathlib import Path
import hashlib
import json
import re
import shutil
from zipfile import ZipFile, ZIP_DEFLATED
from check_irq_vectors import check

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--version',choices=['1.10','1.11'],default='1.11')
version=parser.parse_args().version
major,minor=map(int,version.split('.'))
root = Path(__file__).resolve().parents[3]
build = root / 'build/km002-fw'
base_evidence = root / 'build/janus-clone-upgrade-20261017'
evidence=base_evidence/('v111' if version=='1.11' else '.')
out = base_evidence / f'release-v{version}'
out.mkdir(exist_ok=True)
desktop = Path.home() / 'Desktop'
obj = build / 'obj'
sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()

assert f'0x{major:02d}{minor:02d}u' in (root / 'Janus/firmware/User/app_cfg.h').read_text(encoding='utf-8')
sources = {}
for source in sorted((root / 'Janus/firmware/User').glob('*')):
    if source.suffix in ('.c', '.h'):
        assert source.read_bytes() == (build / 'User' / source.name).read_bytes(), source
        sources[str(source.relative_to(root))] = sha(source)
vendor = {}
for source in sorted((base_evidence / 'repro-usb').glob('*')):
    assert source.read_bytes() == (build / 'usb' / source.name).read_bytes(), source
    vendor[source.name] = sha(source)
assert not check(obj / 'km002.elf'), 'Interrupt vector audit failed'
native = (root / 'build/workspace-janus/Testing/Temporary/LastTest.log').read_text(encoding='utf-8', errors='replace')
assert native.count('Test Passed.') == 25 and 'Test Failed.' not in native
assert 'JANUS_FUZZ_ASAN:BOOL=ON' in (root / 'build/workspace-janus/CMakeCache.txt').read_text(encoding='utf-8')
cross = (evidence / 'cross-final.txt').read_text(encoding='utf-8')
assert 'error:' not in cross and '=== 产物' in cross
ram_bytes=int(re.search(r'RAM:\s+(\d+) B',cross)[1])
assert '__stack_size = 4096;' in (build / 'Ld/Link.ld').read_text()
assert (root / 'build/Apotheosis/Apotheosis.exe').is_file()

binary = (obj / 'km002.bin').read_bytes()
for name, alias in (('km002.hex', 0), ('km002_0x08000000.hex', 0x08000000)):
    image = bytearray(len(binary))
    written = set()
    base = 0
    for line in (obj / name).read_text().splitlines():
        assert line.startswith(':')
        record = bytes.fromhex(line[1:])
        assert sum(record) % 256 == 0 and len(record) == record[0] + 5
        length, kind = record[0], record[3]
        if kind == 4:
            base = int.from_bytes(record[4:-1], 'big') << 16
        elif kind == 2:
            base = int.from_bytes(record[4:-1], 'big') << 4
        elif kind == 0:
            address = base + int.from_bytes(record[1:3], 'big') - alias
            assert 0 <= address and address + length <= len(binary)
            assert not any(i in written for i in range(address, address + length))
            image[address:address + length] = record[4:-1]
            written.update(range(address, address + length))
    assert image == binary and min(written) == 0

fuzz = json.loads((evidence / 'fuzz-final-results.json').read_text())
assert len(fuzz) == 4 and all(r['terminal'] and r['reason'] == 'deadline' for r in fuzz)
for p in (evidence / 'fuzz-final').glob('*.stderr'):
    assert not p.read_text()
cases = sum(r['cases'] for r in fuzz)
for name in ('km002.hex', 'km002_0x08000000.hex', 'km002.bin', 'km002.elf', 'km002.map'):
    shutil.copy2(obj / name, out / name)
firmware = desktop / f'Janus-v{version}-克隆优化.hex'
shutil.copy2(out / 'km002.hex', firmware)
assert sha(firmware) == sha(out / 'km002.hex')

result = dict(version=version, generated=datetime.now().astimezone().isoformat(),
              board_validation='pending user flash; last observed board v1.10 with performance/local identity' if version=='1.11'
                 else 'pending user flash; last confirmed board firmware v1.06',
              native_suites=25, asan=True, fuzz=fuzz, irq_vectors=10,
              firmware_bytes=len(binary), ram_bytes=ram_bytes, stack_bytes=4096,
              hex_sha256=sha(firmware), sources=sources, vendor=vendor,
              host_sources={str(p):sha(root/p) for p in (
                  Path('Apotheosis/src/config/config.h'),Path('Apotheosis/src/config/config.cpp'),
                  Path('Apotheosis/qt_ui/config/ConfigManager.cpp'),Path('Apotheosis/src/mouse/janus_driver.h'))},
              evt_zip_sha256=sha(root / 'build/wch-downloads/CH32V407EVT.ZIP'),
              app_sha256=sha(root / 'build/Apotheosis/Apotheosis.exe'),
              local_git_base='c7f591c80919c17cd9e3cf82eee11f2d4510c775',
              integrated_remote='6811b00226230dd59db2eb123107e701187b48ca')
(out / 'validation.json').write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')

fixes='''本次修复 v1.10 启动仍用默认身份的问题
实机已确认：板上 v1.10 以默认配置启动，PC 看到 1189:8890，未启用克隆。
1. 首次启动/配置失效时，固件和上位机的新配置都默认请求克隆，等待有效鼠标后生效。
2. 删除加载配置时强制改回本地身份的旧限制；已保存的克隆身份和模式可以恢复。
   显式保存为本地身份的值仍然保留；旧上位机配置里若已写了关闭，也仍按保存值运行。
3. 修正模板选择：优先主鼠标设备，避免选中键盘附带的鼠标接口，与插口顺序无关。
4. 鼠标附带的非标准键盘接口原样保留并转发；性能模式另加可合并的键盘接口，
   避免因不支持合成附带接口的格式而拒绝整份鼠标克隆。
这些问题已增加失败复现和修复后的回归。v1.11 还没有刷入实机，不能当作上板验收通过。

''' if version=='1.11' else ''
report = f'''Janus v{version} 克隆优化说明
生成：{result['generated']}
桌面固件：{firmware}
SHA256：{result['hex_sha256']}

{fixes}
这次完成的修改
1. 接入远端性能/透传双模式，并保留此前串口、网口、HUB、看门狗和输入重叠修复。
2. 描述符、名称、序列号、报表按来源设备分别保存；鼠标和键盘的资料不再混用。
   多个鼠标接口也分别留存，重新插拔会使旧资料失效，重新选择模板并报告克隆状态。
3. 原始鼠标报文及辅助接口报文可以转发；只修改需要合并的轴和按键。
   普通转发保留额外按键及未知字段；注入时清除旧相对位移，避免重放上一次动作。
   端点忙、发送失败和位宽溢出有重试或余量保留；辅助端点忙不会阻塞鼠标端点。
4. 实现真实设备的 HID/厂商控制请求代理，包括 GET_REPORT、SET_REPORT、字符串和 BOS。
   分包收齐、真实设备成功后才确认写入；新 SETUP、复位、拔插及超时取消旧事务。
   真实 USB Host 操作放在主循环，重试次数受限，USB 设备中断里不执行阻塞控制传输。
5. 独立 OUT 端点有缓冲、背压和重试，配置数据不再只停在声明的端点上。
   真实 IN 端点通过统一的安全配置解析器轮询，辅助接口原始数据能进入转发路径。
6. 补齐底层枚举、字符串、报表描述符、DMA 和 EP3～EP7 中断完成处理。
   性能模式的自有序列号避开原厂商名/产品名/接口字符串索引，避免名称串位。
   透传模式使用来源的速度语义和 EP0 包长；超出控制器可支持范围时拒绝并回退。
7. 修复节拍重复分频、16 位计数溢出及高速/全速间隔解释错误。
   Host 用 125 微秒时基，分别计算各端点轮询时间，避免把高速间隔直接当毫秒。
   软重连保留 USB2 使用的共享时钟；总线复位丢弃旧转发队列，HUB 断开释放下游按键。

两种模式下主机看到什么
性能模式：USB1 上仍是一台 USB 设备，以选中鼠标为身份模板；缺少可合并键盘接口时添加
          Janus 键盘接口。会调整序列号、端点和上报间隔，优先兼顾键鼠合并及注入。
透传模式：保留模板原有接口、端点、字符串和间隔；不额外添加键盘接口。
          原鼠标模板没有键盘接口时，另插的键盘不会凭空成为第二台独立 USB 设备。
两种模式都包含本次数据保留、资料隔离和请求代理优化。

已完成的后台验证
- 25 组本地回归全部通过：状态/时间重叠、HID 解析与边界、克隆源、原始报文、
  控制请求、OUT 队列、轮询时序、USB 描述符、灯语、推送、串口协议、网口运行时、
  配置保护及上位机连接/驱动等。关键新增纯逻辑模块启用 AddressSanitizer。
- 4 个种子的随机边界测试累计 {cases:,} 个用例，均正常结束，无 ASAN 错误。
- 从原始 WCH EVT ZIP 重新生成 USB 源码；补丁可重复执行；生成文件与本次构建一致。
- WCH RISC-V GCC15 交叉编译成功，10 个启用/核心中断向量审核通过。
- HEX 校验和、地址和 BIN 内容一致；桌面文件与构建文件 SHA256 一致。
- 完整 Apotheosis 上位机构建成功；没有启动或操作 UI。
  Qt 部署工具提示 VCINSTALLDIR 未设置，已有运行库保留；本轮没有进行 UI 验收。
- 固件 FLASH {len(binary):,} 字节，RAM {ram_bytes:,} 字节（含 4,096 字节预留栈）。

仍然有限制，不能称为任意设备的完整克隆
- 本版尚未刷到盒子上，实际 USB 枚举、热插拔、两种模式手感和品牌配置软件需要复验。
  此前其他版本的实机稳定性结果不能算作本版的验收结果。
- 当前配置描述符上限 256 字节；鼠标/键盘及辅助 HID 报表描述符各上限 512 字节，
  控制请求数据上限 512 字节；最多 4 个接口、8 个端点映射，端点号范围 1～7。
- 键盘合并仍限兼容 boot 形状的报表，NKRO 不支持；鼠标合成报文长度上限 255 字节。
  不支持等时端点、可切换备用接口、多个配置的完整代理、运行时切换 boot 协议。
- 超范围或无法按描述符正确发出的布局会回退自带身份，并报告失败原因。
- 厂商软件的私有协议、端点清除停顿等完整恢复语义、休眠/唤醒、其他速度描述符、
  在线更新鼠标固件等未做完整兼容验收；不保证所有品牌软件均可使用。
- 性能档位表示设备输出节拍。实际输入延迟和持续 8K 能力受鼠标、HUB、主循环及
  真实 USB 传输影响，本轮没有测量端到端延迟，也没有宣称实机持续 8K 已达标。

使用与证据
仅在你方便时手动刷入桌面的 v{version}，一次替换即可；本轮没有自动刷机。
上位机：{root / 'build/Apotheosis/Apotheosis.exe'}
构建、回归、随机测试日志和源文件校验清单：{evidence}
固件构建源码归档：{out / f'Janus-v{version}-firmware-source.zip'}
合入依据：origin/main 6811b00226230dd59db2eb123107e701187b48ca。
工作区变更尚未提交或推送，原来的 v1.09 及夜间报告保留。
'''
(out / '说明.txt').write_text(report, encoding='utf-8-sig')
shutil.copy2(out / '说明.txt', desktop / f'Janus-v{version}-克隆优化说明.txt')

# Preserve the exact source inputs, linker stack reservation and build driver.
with ZipFile(out / f'Janus-v{version}-firmware-source.zip', 'w', ZIP_DEFLATED) as archive:
    for directory in ('User', 'usb', 'eth', 'SRC', 'Ld'):
        for p in sorted((build / directory).rglob('*')):
            if p.is_file():
                archive.write(p, p.relative_to(build))
    archive.write(build / 'tools/build.py', 'tools/build.py')
    for name in ('prepare_clone_vendor.py', 'patch_clone_vendor.py', 'check_irq_vectors.py'):
        archive.write(Path(__file__).with_name(name), 'tools/' + name)
    archive.write(out / 'validation.json', 'validation.json')
    archive.write(out / '说明.txt', '说明.txt')
print(json.dumps(dict(firmware=str(firmware), report=str(desktop / f'Janus-v{version}-克隆优化说明.txt'),
                      hex_sha256=sha(firmware), suites=25, fuzz_cases=cases, flash_bytes=len(binary)), ensure_ascii=False))
