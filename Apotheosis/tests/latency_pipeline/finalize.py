"""Record reviewed artifacts after checks and the normal protected build."""
import sys
if '--kx' in sys.argv:
    import runpy
    runpy.run_path(str(__import__('pathlib').Path(__file__).with_name('finalize_kx.py')),run_name='__main__')
    sys.exit(0)
import hashlib
import json
from pathlib import Path
import struct

root=Path(__file__).resolve().parents[3]
out=root/'build/local-release/pipeline-checks'
exe=root/'Release/Apotheosis.exe'
native=root/'build/local-release/vmp/Apotheosis.unpacked.exe'
state=json.loads((root/'build/local-release/vmp/state.json').read_text(encoding='utf-8-sig'))
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest()
assert sha(exe).upper()==state['protectedSha256']
assert sha(native).upper()==state['nativeSha256']
data=exe.read_bytes();pe=struct.unpack_from('<I',data,60)[0]
count=struct.unpack_from('<H',data,pe+6)[0]
table=pe+24+struct.unpack_from('<H',data,pe+20)[0]
sections=[data[table+i*40:table+i*40+8].split(b'\0')[0].decode('ascii',errors='replace') for i in range(count)]
assert any(s.startswith('.apth') for s in sections)
required={
    'checks.log':['checks passed: 39','max_byte_difference=0','max_abs_difference=0.00000000',
                  'Optical finder parity: 16','NV12 GPU checks passed'],
    'capture-checks.log':['Live DirectShow: 32 owned raw frames','16 legacy frames after switch passed',
                          'Live DirectShow reopen: 3 release/open cycles'],
    'mf-checks.log':['Live MF: 32 owned raw frames','16 legacy frames after switch passed',
                     'MF legacy-to-raw restart: 16 frames passed','Live MF reopen: 3 release/open cycles'],
    'ui-checks.log':['Offscreen timing table: rows, values, missing samples and rendering passed'],
    'io-fixes.log':['Capture recovery:','Gamepad startup compensation: 32',
                    'PASS: real kmNet client -> Qt UDP bridge -> simulated early-firmware board:',
                    'Repeated-target regression: old empty-as-stale contract reproduces 2 extra results',
                    'Independent response transport: API9 rejects before write',
                    'Independent response mapper: 128 cases'],
    'response-checks.log':['PASS: API10 switched response dispatch',
                           'PASS: independent response Flash v3 roundtrip and legacy v1/v2 migration',
                           'Independent response UI: separate edits, all switched controls, persistence and reload passed',
                           'Independent gamepad mapping: 1207 checks, 0 failures'],
    'control-regression.log':['PASS frame-based loss handling',
                               'PASS integrated controller output',
                               'PASS controller loss/reacquisition and 2D/3D/legacy transitions',
                               'PASS exact 2D/3D control equivalence'],
}
logs=[]
for name,needles in required.items():
    p=out/name;body=p.read_text(encoding='utf-8')
    for needle in needles:assert needle in body,(name,needle)
    logs.append({'path':str(p),'sha256':sha(p),'checks':needles})
files=[
    'src/capture/raw_nv12_frame.h','src/capture/capture.h','src/capture/capture.cpp',
    'src/capture/mf_capture.h','src/capture/mf_capture.cpp','src/capture/dshow_capture.cpp',
    'src/detector/i_detector.h','src/detector/trt_detector.h','src/detector/trt_detector.cpp',
    'src/detector/cuda_preprocess.h','src/detector/cuda_preprocess.cu',
    'src/crosshair/crosshair_runtime.h','src/crosshair/crosshair_runtime.cpp',
    'src/crosshair/nv12_search_regions.h','src/runtime/same_frame_worker.h',
    'src/runtime/pipeline_timings.h','src/runtime/latency_probe.h','src/runtime/aim_loop.cpp',
    'src/control/recovered_aim_controller.cpp','src/mouse/mouse.cpp','src/config/config.cpp','src/config/config.h',
    'qt_ui/config/ConfigManager.h','qt_ui/config/ConfigManager.cpp','qt_ui/config/config_bridge.cpp',
    'qt_ui/pages/CapturePage.h','qt_ui/pages/CapturePage.cpp','qt_ui/pages/StatsPage.h',
    'qt_ui/pages/StatsPage.cpp','qt_ui/MainWindow.cpp',
    'src/capture/capture_recovery.h','src/control/controller_contract.h',
    'src/mouse/janus_driver.h','src/mouse/janus_driver.cpp',
    'qt_ui/hardware/JanusNetBridge.cpp','qt_ui/widgets/GamepadMappingWidget.cpp',
    'qt_ui/pages/JanusControlPage.cpp','qt_ui/pages/JanusControlPage.h',
]
firmware=root.parent/'tool/janus-maintenance/build/firmware'
firmware_state=json.loads((firmware/'build-manifest.json').read_text(encoding='utf-8'))
for name,expected in firmware_state['outputs'].items():
    artifact=firmware/'obj'/name
    if not artifact.exists() and name in firmware_state.get('archived_outputs',{}):
        artifact=Path(firmware_state['archived_outputs'][name])
    assert sha(artifact)==expected
firmware_sources=['gamepad.c','gamepad.h','dev_hid.c','dev_hid.h','dispatch.c','cfg_store.c','app_cfg.h','proto.h']
for name in firmware_sources:assert sha(root/'Janus/firmware/User'/name)==sha(firmware/'User'/name)
# Check every HEX record and compare the reconstructed flash bytes with BIN.
flash={};upper=0;ended=False
primary_hex=firmware/'obj/km002.hex'
for line in primary_hex.read_text().splitlines():
    record=bytes.fromhex(line[1:]);assert line.startswith(':') and sum(record)%256==0 and len(record)==record[0]+5
    count,address,kind=record[0],int.from_bytes(record[1:3],'big'),record[3]
    if kind==4:upper=int.from_bytes(record[4:6],'big')<<16
    elif kind==2:upper=int.from_bytes(record[4:6],'big')<<4
    elif kind==0:
        for offset,value in enumerate(record[4:4+count]):flash[upper+address+offset]=value
    elif kind==1:ended=True
    elif kind==5:assert int.from_bytes(record[4:8],'big')==0
assert ended and min(flash)==0 and max(flash)<0x7F000
rebuilt=bytes(flash.get(at,0) for at in range(min(flash),max(flash)+1))
assert rebuilt==(firmware/'obj/km002.bin').read_bytes()
delivery_hex=firmware/'obj/Janus1.22.hex'
if delivery_hex.exists():assert delivery_hex.read_bytes()==primary_hex.read_bytes()
manifest={
    'date':'2026-11-03','status':'IMPLEMENTED_PROTECTED_BUILD_AND_COMPONENT_CHECKS_PASSED',
    'exe':str(exe),'size':exe.stat().st_size,'sha256':sha(exe),'native_sha256':sha(native),
    'pe_sections':sections,'build_entry':'build-vmp.ps1','build_state':state,
    'features':['Latest owned raw NV12 before GPU work, native MF/DirectShow',
                'NV12 fused model preprocessing; preserve backend-specific color rules',
                'Same-frame color worker with independent CUDA/CPU workspaces',
                'Compatible fallbacks and two runtime comparison switches',
                '29 detailed timing categories, actual samples, window mean/p95, CUDA Graph event nodes',
                'Device no-frame recovery and session-local NV12 compatibility fallback',
                'NET compact/full packets and acknowledged native mouse primitives',
                'Fresh empty observations release legacy selection state while holding the hotkey',
                'Independent normal/switched mouse-response banks, board-side selection and API10 readback'],
    'validation_logs':logs,
    'source_snapshots':[{'path':str(root/'Apotheosis'/name),'sha256':sha(root/'Apotheosis'/name)} for name in files],
    'shared_source_snapshots':[{'path':str(root/'Janus/host/janus'/name),'sha256':sha(root/'Janus/host/janus'/name)}
        for name in ['kmnet_protocol.cpp','janus_proto.h','janus_proto.cpp','janus_connection.cpp']],
    'firmware':{'directory':str(firmware),'manifest':firmware_state,'flashed':False,
        'primary_hex':str(primary_hex),'primary_flash_base':0,'primary_hex_sha256':sha(primary_hex),
        'delivery_hex':str(delivery_hex) if delivery_hex.exists() else str(primary_hex),
        'hex_equals_bin':True,'bytes':len(rebuilt),'required_api_for_independent_responses':10,
        'source_snapshots':[{'path':str(root/'Janus/firmware/User'/name),'sha256':sha(root/'Janus/firmware/User'/name)} for name in firmware_sources]},
    'limits':['No lower-PC TensorRT + Janus + game end-to-end comparison available',
              'No claimed reduction of the reported 25 ms',
              'GPU equivalence tests run locally on GTX 750 Ti; not a lower-PC performance benchmark',
              'Whole-image features and unsupported raw geometries use the existing capture path',
              'Color overlap requires force-new enabled and extra-frequency disabled; other modes retain legacy scheduling',
              'Reported customer no-signal and NET failures could not be observed on their computers',
              'Independent response banks require matching API10 board firmware; the candidate has not been flashed or physically tested',
              'Repeated-target result is a controller regression, not a measured lower-PC Kx millisecond result',
              'Automatic approval rejected temporary test artifact cleanup as blocked by policy; cache retained'],
}
(out/'validation.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding='utf-8')
report='''下位机低延迟优化：实现与验证
2026-11-03

交付：D:\\Kaochuan\\Apotheosis\\Release\\Apotheosis.exe
通过固定 build-vmp.ps1 增量构建和现有 VMP 项目处理，原生/保护文件哈希与 state.json 一致。
本次没有刷写设备，没有改显示模式、模型权重或授权组件。
Janus源固件已增加两套独立鼠标响应，并完成API10候选构建；尚未进行实体板子刷写与外设验收。

已实现
1. 原生 MF、DirectShow 增加独立持有的原始 NV12 最新槽。
   检测器取走该帧后才上传、处理，未选中的帧不提交对应 GPU 转色。
   数据仍需从采集回调复制到自有缓冲，不宣称 USB→GPU 零拷贝。
2. GPU 核直接从 NV12 生成模型的 RGB/CHW/FP16 输入，融合转色、缩放与归一化，
   省掉完整 BGR 中间图；输入输出尺寸相同有单次采样路径。
   MF 复现原 NPP 规则，DS 复现原 BT.601 limited 整数规则。
   原始 NV12 同时适配 CUDA Graph staging，保持模型与输出坐标映射。
3. 强制同帧且关闭额外找色频率时，选定帧的找色任务尽早交给独立线程，与推理重叠。
   CPU/GPU 工作区独立；任务持有图像；按该帧的 future 汇合；失效配置不发布结果。
   找色尚未完成仍需等待，不保证所有 GPU 上都能完全重叠。
   额外找色频率开启时沿用原调度，避免重复处理或改变额外采样预算。
   找色只转换所需区域，光学长白/黑线额外保留 65/110 像素上下文，
   偏移搜索框另补中心否决区域，保持原形状规则；算法本身未重写。
   找色漏检保持三帧、再回中心等行为沿用原逻辑。
4. 采集页增加“NV12 按需处理”“同帧找色并行”开关，默认开。
   预览、自动采样、截图、圆形遮罩、镭射、宏视觉、深度图、额外找色频率等
   需要现有完整图像路径的场景保留兼容处理；缩放等不支持的原始几何同样回退。
   统计页“当前实际路径”用于确认本帧究竟启用了什么，不能只凭开关推定快路已启用。

后续问题修复（2026-11-03）
1. 采集设备首帧超过5秒、运行中断帧超过2秒时释放并重开，重试间隔至少1秒。
   低帧率保留至少4个帧周期，不对静止桌面或网络源套用此规则。
   NV12新路径超时则本次会话改用兼容BGR交接后重开；保留用户设置，主动重新初始化时可重试。
   补充接口/模式/源帧率估计及MF HRESULT、流结束日志。
   此处修复无帧后一直卡住的恢复缺口，不声称已经复现反馈者的全部无信号原因。
2. NET映射兼容32/72字节鼠标包、24/28字节键盘包及-32768鼠标坐标。
   鼠标转发改用确认过的按键绝对态/原始移动/滚轮指令，避开旧固件整帧指令长度错误；
   同步主程序按键缓存，保留重传去重、失败回执和停止释放。界面显示转发/拒绝统计。
   保留100ms健康心跳，防止正常长按触发板子默认500ms断连释放；连续3次失败才重连。
   已用真实kmNet客户端→实际Qt服务→模拟早期固件测试；未测反馈者的真实板子USB输出。
3. 旧版共享鼠标响应已按用户新要求替换为“原布局鼠标响应”“切换后鼠标响应”两套独立参数。
   普通/开镜倍率、起动补偿、曲线、平滑、回中、XY反转分别保存。
   板内物理切换边沿选择对应响应，不靠电脑轮询改参；切回恢复原响应，键盘输入不添加鼠标补偿。
   旧56/76字节配置及Flash JGP v1/v2迁移时将原值复制到切换后分组，此后修改互不联动。
   新Flash JGP v3保存完整两套，原映射协议仍为56/63字节，另用12字节命令传切换后响应。
   不同的两套响应要求API10；程序对API9及更老固件在写映射之前拒绝并提示更新，避免静默丢失参数。
   32组同值兼容、128组独立响应、API9/10收发与失败回执、Flash迁移和Qt离屏持久化验证通过。
   配套固件在D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/，正式使用零起始地址的km002.hex/Janus1.22.hex，
   与此前Release/Janus-v1.21.hex的地址格式一致。上次误给了0x08000000地址别名版本，交付已纠正。
   HEX逐记录校验且重建字节与BIN完全一致；本次只纠正HEX地址格式，程序载荷未改变。
   完整固件中断向量检查通过，尚未刷入实体板子。仅替换EXE不足以启用不同的两套板内响应。
4. Kx持续按住时的重复目标：有效空白帧被当成过期检测，旧目标未经过原有的三次丢失释放，
   下一目标因此额外等待两次控制结果。新增有效画面标记，使空结果也推进丢失状态；
   空白画面找不到准星时同样释放旧选择，实际过期帧仍禁止输出，世界模型沿用原失锁策略。
   回归中旧契约首轮0次、后续每轮多等2次；修复后5轮均0次，覆盖60/240Hz、准星丢失。
   这是控制器仿真结果，不是实测Kx降低了固定8.33ms，也不代表真实闭环其他阶段没有等待。

耗时记录
统计页新增“完整阶段耗时记录”，共29项，显示最近、窗口平均、P95、累计峰值与样本数。
平均与P95来自最近最多256个真实样本；两秒无新样本显示未采样。
现有耗时日志新增 STAGE 原始样本（capture_ns/seq/finished_ns/ms）和 STAGES_V2 汇总。
日志由后台线程批量落盘；热路径只写有界内存缓冲，溢出会显式报告 TRACE_DROPPED。
Graph 使用可在图外等待和读取的事件节点，能区分预处理、模型执行和结果回传。
找色处理、剩余等待、GPU/CPU、父项/子项分别记录，不能直接把所有行相加。
旧摘要中的 avg 等字段仍为 EMA，不是逐帧分位数；旧独立日志分析脚本未改。
采集卡内部 HDMI→USB、HID 到达及游戏生效不能由这些主机时间点直接测出。

验证
- 39项生命周期、队列替换/取消、异常、帧绑定、三帧回退、区域上下文、统计与日志落盘检查。
- 本机GPU：196608个测试颜色通道与原 NPP 完全一致，测试模型张量 FP16 差异为0；
  DS limited规则与原 GPU 转换及对应张量一致。
- 验证非零裁切的UV平面偏移、小区域写入边界、五次连续Graph事件同步/分段。
- 16组GPU找色对照：圆点、长白/黑线、偏移框中心否决、两种色彩规则、full_range开关，
  完整图像与区域图像的找色输出一致。
- 实机MF、DS各32张原始帧，持有帧数据稳定、生产端稳定期GPU图像分配增量为0；
  各自切回原路径后连续16帧通过；MF再次切回原始路径后16帧通过，
  等待条件随当前模式切换，避免旧槽残留导致空转。
- Qt离屏检查29行、数值和未采样显示；页面截图 timing-table.png 已核对。
- 实机MF、DS各3次释放/重开，每次8帧通过；超时策略检查覆盖短间隔、重试和低帧率。
- 原控制器、动态瞄点和世界模型逻辑回归通过，覆盖短暂丢失、稳定身份及2D/3D切换。

收益边界
上述证明功能路径、像素/张量及交接正确性；不是下位机的端到端降延迟成绩。
当前机器是游戏主机，未取得下位机与Janus的完整实战对照，不宣称已降低25ms到某个数值。
建议在下位机相同模型/尺寸/实际帧率/功能开关下，用两项开关分别对照，
结合实际路径、分段原始样本及主机Kx成绩判断收益。

文件哈希与日志索引：同目录 validation.json。
临时测试文件清理被自动审批以 blocked by policy 拒绝，未给出具体原因，测试缓存因此保留。
'''
(out/'实现与验证.txt').write_text(report,encoding='utf-8')
print(json.dumps({'exe':str(exe),'sha256':sha(exe),'bytes':exe.stat().st_size,
    'source_files':len(files),'log_checks':len(logs),'report':str(out/'实现与验证.txt')},ensure_ascii=False))
