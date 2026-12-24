"""Record only the current NV12 color checks and preserve previous validation."""
from pathlib import Path
import hashlib
import json
import struct

root=Path(__file__).resolve().parents[3]
out=root/'build/local-release/pipeline-checks'
exe=root/'Release/Apotheosis.exe'
native=root/'build/local-release/vmp/Apotheosis.unpacked.exe'
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()
state=json.loads((root/'build/local-release/vmp/state.json').read_text(encoding='utf-8-sig'))
assert sha(exe)==state['protectedSha256'].upper()
assert sha(native)==state['nativeSha256'].upper() and sha(exe)!=sha(native)
data=exe.read_bytes();pe=struct.unpack_from('<I',data,60)[0]
assert struct.unpack_from('<H',data,pe+4)[0]==0x8664
table=pe+24+struct.unpack_from('<H',data,pe+20)[0]
sections=[data[table+i*40:table+i*40+8].split(b'\0')[0].decode('ascii') for i in range(struct.unpack_from('<H',data,pe+6)[0])]
assert any(s.startswith('.apth') for s in sections)
project=root/'Apotheosis/client/launcher/protect/apotheosis.vmp'
assert sha(project)==state['projectSha256'].upper()
required={
    'checks.log':['checks passed: 110','max_byte_difference=0','max_abs_difference=0.00000000',
                  '48 full-image/partial-region comparisons passed','4 range/matrix policies',
                  'NV12 GPU checks passed'],
    'mf-checks.log':['MF media-type color parsing:','Independent negotiated MF color: BT.709 limited (16..235)',
                     'MF legacy-to-raw restart: 16 frames passed','Live MF reopen: 3 release/open cycles',
                     'Live MF CPU decoder: 8 frames passed','MF callback diagnostics:'],
    'nv12-color-build.log':['VMP executable ready:'],
}
logs=[]
for name,needles in required.items():
    path=out/name
    body=path.read_bytes()
    text=body.decode('utf-16' if body.startswith(b'\xff\xfe') else 'utf-8-sig',errors='replace')
    for needle in needles:assert needle in text,(name,needle)
    logs.append({'path':str(path),'sha256':sha(path),'checks':needles})
chart=json.loads((out/'nv12-color-chart.json').read_text(encoding='utf-8'))
assert chart['old_mf_patch_rgb_mae']>10 and chart['new_bt709_limited_patch_rgb_mae']<1
files=[
    'src/capture/nv12_color.h','src/capture/mf_nv12_color.h','src/capture/raw_nv12_frame.h',
    'src/capture/mf_capture.h','src/capture/mf_capture.cpp','src/capture/gpu_color_ops.h','src/capture/gpu_color_ops.cu',
    'src/detector/cuda_preprocess.h','src/detector/cuda_preprocess.cu','src/detector/trt_detector.cpp',
    'src/crosshair/crosshair_runtime.cpp','tests/latency_pipeline/test_pipeline.cpp','tests/latency_pipeline/test_mf.cpp',
    'tests/latency_pipeline/test_nv12.cu','tests/latency_pipeline/finder_regions_check.h',
    'tests/latency_pipeline/nv12_color_check.h','tests/latency_pipeline/run.py',
    'tests/latency_pipeline/analyze_nv12_color.py','tests/latency_pipeline/finalize_nv12_color.py',
]
manifest={
    'date':'2026-11-05','status':'PROTECTED_BUILD_AND_TARGETED_NV12_COLOR_CHECKS_PASSED',
    'feature':'MF NV12 negotiated range/matrix shared by raw inference, crosshair and preview fallback',
    'exe':str(exe),'size':exe.stat().st_size,'sha256':sha(exe),'native_sha256':sha(native),
    'build_entry':'build-vmp.ps1','build_state':state,'pe_sections':sections,
    'color_chart':chart,'validation_logs':logs,
    'sources':[{'path':str(root/'Apotheosis'/f),'sha256':sha(root/'Apotheosis'/f)} for f in files],
    'behavior':[
        'Read negotiated MF nominal range and YUV matrix on open and media-type changes; snapshot per frame/job.',
        'Support full/limited BT.601 and BT.709. Incomplete/unsupported metadata retains previous MF fallback.',
        'DirectShow legacy limited-601 and unknown-MF legacy-NPP behavior preserved and GPU regression checked.',
        'CPU/GPU color conversion shares Q16 byte rounding; sparse crosshair and tensor preprocessing use the same policy.',
        'CUDA Graph staging includes color matrix/range in the recapture decision.',
        'Raw NV12 path still performs color conversion within fused preprocessing; no extra full-frame BGR stage or queue.',
    ],
    'limits':[
        'Current live device KUHAIMI 048D:CA30, 640x480 NV12 ~240fps; other devices not live verified.',
        'Chart is a saved real-card digital test, repeated static patches, not independent game scenes.',
        'No game/model confidence/crosshair miss-rate/Janus/end-to-end latency measurement was performed.',
        'Hardware NV12 chroma sampling and missing tiny-reticle chroma are unchanged.',
        'Existing color presets should be sampled again because corrected RGB/HSV differs.',
        'Prior unrelated PID motion_timing baseline failure is preserved in previous_validation and was not rerun.',
        'No firmware flash, display configuration, authorization, launcher, server or Janus change.',
        'Deletion of temporary test helpers was rejected by automatic approval review (blocked by policy); helpers remain in the existing build cache.',
    ],
}
(out/'nv12-color-validation.json').write_text(json.dumps(manifest,ensure_ascii=False,indent=2),encoding='utf-8')
index=out/'validation.json'
previous=json.loads(index.read_text(encoding='utf-8-sig')) if index.exists() else {}
current=dict(manifest)
current['previous_validation']=previous.get('previous_validation') if previous.get('sha256')==manifest['sha256'] and previous.get('feature')==manifest['feature'] else previous
index.write_text(json.dumps(current,ensure_ascii=False,indent=2),encoding='utf-8')
report=f'''NV12 颜色规则修复：实现与验证（2026-11-05）

交付：{exe}
大小：{manifest['size']} 字节
SHA256：{manifest['sha256']}
构建：固定 build-vmp.ps1，既有增量缓存、既有 VMP 项目；原生与保护哈希均匹配 state.json。

修复：实测报告有限范围 BT.709；旧 MF GPU 和按需 NV12 路径曾按全范围旧 YUV 系数处理。
现在读取当前 MF 媒体类型的范围/矩阵，逐帧保留；支持全/有限范围 BT.601/709。
模型融合预处理、准星找色 ROI、GPU 预览/兼容回退与 CPU 预览共享颜色规则。
颜色切换会使 CUDA Graph 重新捕获，旧帧使用自己的颜色快照。
不根据裁切后的分辨率猜矩阵；缺失/不支持的属性沿用旧规则。DirectShow 原 601 有限范围保持兼容。
按需 NV12 不新增整帧 BGR 处理、图像复制或排队。

已验证：110 项 CPU 所有权/颜色元数据/并发/耗时检查；旧 MF NPP 字节与张量差异为 0；DS 原路径一致。
48 组找色全图/局部对照通过（点准星、黑白辅助线、偏心排除、六种颜色策略）。
四种 601/709、全/有限范围：CPU/GPU 字节一致；预览/找色/融合张量与 CUDA Graph 重复运行一致。
不同步长、裁切偏移、ROI 外哨兵检查通过；与独立双精度标准公式最大差异 1/255。
实卡：MF 原始 32 帧、转 GPU 预览 16 帧、切回原始 16 帧；关闭重开 3 次每次 8 帧；CPU 8 帧。
各次读取 BT.709 有限范围；原始帧持有期间像素稳定，无生产者稳态 GPU 分配；诊断回调正常。
先前保存的原始色卡帧，经本次生产 GPU 代码转换：32 色块内部 RGB 平均绝对误差
由 {chart['old_mf_patch_rgb_mae']:.5f} 降至 {chart['new_bt709_limited_patch_rgb_mae']:.5f}（0..255）。
黑色 (16,16,16) → (0,0,0)，白色 (235,235,235) → (255,255,255)，纯红 (190,8,10) → (255,1,0)。
这仅验证色彩解码。未进行真实游戏/模型置信度/找色误识别率/端到端延迟验收，不宣称延迟下降。
未更改硬件色度采样，不能补回亚像素准星已丢失的颜色；修改后请重新取色保存准星颜色档。

未刷固件、改显示配置或授权/启动器/服务器/Janus。旧 PID 已有 motion_timing 失败未重测或掩盖。
证据：nv12-color-validation.json、nv12-color-chart.json、nv12-color-before-after.png、checks.log、mf-checks.log、nv12-color-build.log。
validation.json 保留 previous_validation 历史；旧检查不充当本轮已通过项。
临时测试 EXE/OBJ/LIB/EXP 清理被自动审批以 blocked by policy 拒绝，未执行，仍留在原构建缓存。
'''
(out/'NV12颜色修复验证.txt').write_text(report,encoding='utf-8')
print(json.dumps({k:manifest[k] for k in ('status','exe','size','sha256')},ensure_ascii=False,indent=2))
