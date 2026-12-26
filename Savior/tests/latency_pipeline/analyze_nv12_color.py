"""Check production GPU output against a saved digital source chart (no live window)."""
from pathlib import Path
import hashlib
import json
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

root = Path(__file__).resolve().parents[3]
out = root / 'build/local-release/pipeline-checks'
fixture = Path(sys.argv[1])
raw = np.frombuffer(fixture.read_bytes(), np.uint8)
assert raw.size == 640*480*3//2
source = np.fromfile(fixture.parent/'desktop-patch.bgra', np.uint8).reshape(200,320,4)[:160,:,[2,1,0]]
gpu = np.fromfile(out/'color-fixture-fixed.bgr', np.uint8).reshape(480,640,3)[:,:,::-1]
y = raw[:640*480].reshape(480,640).astype(np.float32)
uv = raw[640*480:].reshape(240,320,2).astype(np.float32)
uv = np.repeat(np.repeat(uv,2,axis=0),2,axis=1)-128
u,v = uv[:,:,0],uv[:,:,1]
old = np.clip(np.stack((y+np.float32(1.13983)*v,
    y-np.float32(.39465)*u-np.float32(.58060)*v,y+np.float32(2.03211)*u),axis=2),0,255).astype(np.uint8)
old, fixed = old[140:300,160:480], gpu[140:300,160:480]
def patches(image):
    return np.asarray([np.median(image[(i//8)*40+8:(i//8)*40+32,(i%8)*40+8:(i%8)*40+32],axis=(0,1)) for i in range(32)])
ref, before, after = map(patches,(source,old,fixed))
mae_before,mae_after = float(np.abs(before-ref).mean()),float(np.abs(after-ref).mean())
assert mae_after < 1 and mae_before > 10
assert tuple(after[0]) == (0,0,0) and tuple(after[7]) == (255,255,255)
assert tuple(after[8]) == (255,1,0)
report = {
    'fixture':str(fixture),'fixture_sha256':hashlib.sha256(fixture.read_bytes()).hexdigest(),
    'production_gpu_bgr_sha256':hashlib.sha256((out/'color-fixture-fixed.bgr').read_bytes()).hexdigest(),
    'source':'saved 640x480 raw NV12, 32 known digital RGB patches, no new capture or firmware writes',
    'old_mf_patch_rgb_mae':mae_before,'new_bt709_limited_patch_rgb_mae':mae_after,
    'reference_rgb':ref.astype(int).tolist(),'old_rgb':before.astype(int).tolist(),'new_rgb':after.astype(int).tolist(),
    'limits':['Patch-interior conversion error only; not game confidence, crosshair miss rate or end-to-end latency.',
              'NV12 hardware chroma sampling and missing chroma in subpixel reticles are unchanged.']
}
(out/'nv12-color-chart.json').write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')
font = ImageFont.truetype('C:/Windows/Fonts/msyh.ttc',20)
small = ImageFont.truetype('C:/Windows/Fonts/msyh.ttc',16)
image = Image.new('RGB',(1250,490),(20,24,30));draw = ImageDraw.Draw(image)
draw.text((16,12),'原始 NV12：修改程序前后对比',font=font,fill='white')
draw.text((16,44),'同一份已保存色卡帧；右图由修改后的生产 GPU 解码代码生成。',font=small,fill='#ccd4de')
for i,(label,pixels,error,colors) in enumerate((('桌面原始 RGB',source,None,ref),('旧 MF 规则',old,mae_before,before),('新程序：BT.709 有限范围',fixed,mae_after,after))):
    x=14+i*415
    draw.text((x,82),label,font=font,fill='white')
    image.paste(Image.fromarray(pixels).resize((400,200),Image.Resampling.NEAREST),(x,114))
    if error is not None:draw.text((x,326),f'色块内部 RGB 平均绝对误差：{error:.2f}',font=small,fill='#ffda76')
    for j,index in enumerate((0,7,8,11)):
        bx=x+(j%2)*205;by=365+(j//2)*42;rgb=tuple(map(int,colors[index]))
        draw.rectangle((bx,by,bx+25,by+26),fill=rgb)
        draw.text((bx+32,by+2),str(rgb),font=small,fill='white')
draw.text((16,460),'此结果验证颜色解码；不代表识别率或延迟已改善，也不能补回 NV12 丢失的色度。',font=small,fill='#bbc5d0')
image.save(out/'nv12-color-before-after.png')
print(json.dumps({k:report[k] for k in ('old_mf_patch_rgb_mae','new_bt709_limited_patch_rgb_mae')},indent=2))
