"""Verify this diagnostic change without promoting unavailable live tests to passes."""
import hashlib
import json
from pathlib import Path
import struct

root=Path(__file__).resolve().parents[3]
out=root/'build/local-release/pipeline-checks'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()
exe=root/'Release/Apotheosis.exe'
native=root/'build/local-release/vmp/Apotheosis.unpacked.exe'
state=json.loads((root/'build/local-release/vmp/state.json').read_text(encoding='utf-8-sig'))
assert sha(exe)==state['protectedSha256'] and sha(native)==state['nativeSha256']
assert state['projectSha256']==sha(root/'Apotheosis/client/launcher/protect/apotheosis.vmp')
pe=exe.read_bytes();offset=struct.unpack_from('<I',pe,60)[0]
count=struct.unpack_from('<H',pe,offset+6)[0]
table=offset+24+struct.unpack_from('<H',pe,offset+20)[0]
sections=[pe[table+i*40:table+i*40+8].split(b'\0')[0].decode('ascii',errors='replace') for i in range(count)]
assert any(s.startswith('.apth') for s in sections)
requirements={
 'kx-checks.log':['first visible frame survives skipped inference','no live writes',
                  'concurrent acquisition/inference/control and stop during image copy passed',
                  'automatic stop/export passed','export error reporting and restart passed',
                  'Offscreen timing table and Kx start/stop/export button/status lifecycle passed'],
 'kx-report-checks.log':['exact 2/3-frame gaps passed'],
}
checks=[]
for name,needles in requirements.items():
    file=out/name;body=file.read_text(encoding='utf-8-sig')
    for needle in needles:assert needle in body,(name,needle)
    checks.append(dict(path=str(file),sha256=sha(file),status='PASSED',assertions=needles))
for name,needle in [('capture-checks.log','SKIP: no 640x480 NV12 240fps capture device'),('mf-checks.log','SKIP: no MF capture device')]:
    file=out/name;body=file.read_text(encoding='utf-8')
    assert needle in body
    checks.append(dict(path=str(file),sha256=sha(file),status='RUNTIME_SKIPPED',reason=needle))
sources=['Apotheosis/CMakeLists.txt','Apotheosis/src/runtime/kx_diagnostics.h',
 'Apotheosis/src/runtime/kx_diagnostics.cpp','Apotheosis/src/capture/mf_capture.cpp',
 'Apotheosis/src/capture/dshow_capture.cpp','Apotheosis/src/detector/trt_detector.cpp',
 'Apotheosis/src/runtime/aim_loop.cpp','Apotheosis/src/mouse/mouse.cpp','Apotheosis/src/Apotheosis.cpp',
 'Apotheosis/qt_ui/pages/StatsPage.cpp','Apotheosis/tests/latency_pipeline/test_kx.cpp',
 'Apotheosis/tests/latency_pipeline/test_kx_report.cjs','Apotheosis/tests/latency_pipeline/test_ui.cpp']
manifest=dict(date='2026-11-03',status='KX_COMPONENT_CHECKS_PASSED_PROTECTED_BUILD_LIVE_CAPTURE_UNAVAILABLE',
 exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),native_sha256=sha(native),pe_sections=sections,
 build_entry='build-vmp.ps1',build_state=state,checks=checks,
 sources=[dict(path=str(root/f),sha256=sha(root/f)) for f in sources],
 feature='Opt-in Kx receive-frame/accepted-detection/control/send correlation with bounded memory clips and offline viewer',
 limits=['Live MF/DirectShow camera capture could not run: no required local capture device/mode.',
         'Actual lower-PC TensorRT/Janus/Kx end-to-end acceptance remains untested.',
         'Diagnostics add sample mapping, image-copy and event-recording overhead.',
         'No capture firmware, display topology or input hardware was changed.',
         'First visible target is manually annotated; arbitrary nonempty detections must be checked against the target.'])
(out/'kx-validation.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding='utf-8')
index=out/'validation.json'
previous=json.loads(index.read_text(encoding='utf-8')) if index.exists() else {}
if previous.get('status')==manifest['status']:previous=previous.get('previous_validation',previous)
index.write_text(json.dumps({**manifest,'previous_validation':previous},ensure_ascii=False,indent=2),encoding='utf-8')
report=(f'Kx 逐帧诊断已构建并通过组件检查。\nEXE：{exe}\n大小：{manifest["size"]}\nSHA256：{manifest["sha256"]}\n'
 '使用：监控 → 性能统计 → Kx 逐帧诊断 → 开始记录；照常运行 Kx 10 轮，再停止并保存。\n'
 '打开逐帧报告，选择一组移动，标记目标首次可见帧，比较检测、选中与发送所用的源帧。\n'
 '记录在 EXE 同目录 logs/kx_trace_*/ 中。分享记录时需要整个目录，单个 CSV 不包含图像。\n'
 '最长 90 秒；每组保留最多 24 张移动前图像、8 张移动后图像，最多 16 组；达到图像预算时提前保存。\n'
 '只在开启期间记录；图像中心最多 640×640 灰度。本诊断测试中不写盘、不提交额外 CUDA 任务；原有耗时日志照常。\n'
 '灰度复制在事件锁之外执行；诊断缺口、失败发送、缓存不足及测量限制在报告中显示。\n'
 '已验证：跳过可见首帧的模拟、2/3 帧差、NV12 步长与 BGRA 倒置、异常样本、并发停止、自动停止、保存失败重试、Qt 按钮、HTML 导航与标记。\n'
 'MF/DirectShow 接收代码编译通过；当前电脑无相应设备/模式，真实取帧跳过。下位机实际闭环尚待测试，不宣称延迟已降低。\n'
 '此报告只覆盖本次诊断新增；validation.json 内 previous_validation 为此前版本的历史验证记录。\n')
(out/'Kx逐帧诊断验证.txt').write_text(report,encoding='utf-8')
print(json.dumps({k:manifest[k] for k in ['status','exe','size','sha256']},ensure_ascii=False,indent=2))
