"""Prepare Python references for the real C++ runtime using the frozen holdout."""
from pathlib import Path
import json,hashlib,sys
import numpy as np
DATA=Path('D:/Kaochuan/图/optic_training_20261119')
ROOT=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(DATA/'scripts'))
from shape_input import prepare,decode
import onnxruntime as ort
def main():
    work=ROOT/'build/local-release/pipeline-checks/nov19-optic-model';out=work/'fixtures';out.mkdir(exist_ok=True)
    rows=json.loads((DATA/'reports/labelled_manifest_v3.json').read_text(encoding='utf-8'));rows=[r for r in rows if r['split']=='test']
    session=ort.InferenceSession(str(DATA/'models/optic_shape_v3.onnx'),providers=['CPUExecutionProvider']);items=[];nv=set()
    for r in rows:
        x=prepare(decode(r['path'])).transpose(2,0,1).astype(np.float32)/255;path=out/(str(r['id'])+'.f32');x.tofile(path);p=session.run(None,{'image':x[None]})[0][0];c=int(p.argmax());use=bool(c==r['label'] and c<5 and p[c]>.95 and c not in nv)
        if use:nv.add(c)
        items.append(dict(id=r['id'],path=r['path'],input=str(path),probabilities=p.tolist(),label=r['label'],nv12=use))
    (work/'model-fixtures.json').write_text(json.dumps(dict(model_sha256=hashlib.sha256((DATA/'models/optic_shape_v3.onnx').read_bytes()).hexdigest().upper(),examples=items),ensure_ascii=False,indent=2),encoding='utf-8')
    print('prepared',len(items),'real held-out captures; NV12 classes',sorted(nv))
if __name__=='__main__':main()
