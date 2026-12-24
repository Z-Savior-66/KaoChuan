"""Verify this explicitly requested native/no-login main executable."""
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment


def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def main():
    exe=ROOT/'Release/Apotheosis.exe'
    state=json.loads((ROOT/'build/local-release/native-test/state.json').read_text(encoding='utf-8-sig'))
    assert sha(exe)==state['sha256'] and state['mode']=='LOCAL_TEST_NO_LOGIN_NO_VMP'
    data=exe.read_bytes();pe=struct.unpack_from('<I',data,60)[0]
    table=pe+24+struct.unpack_from('<H',data,pe+20)[0]
    sections=[data[table+40*i:table+40*i+8].split(b'\0')[0].decode('ascii',errors='replace') for i in range(struct.unpack_from('<H',data,pe+6)[0])]
    assert not any(s.startswith('.apth') or s.startswith('.vmp') for s in sections)
    assert b'VMProtectSDK64.dll' not in data and b'VMProtectSDK32.dll' not in data
    cache=(ROOT/'build/local-release/CMakeCache.txt').read_text(encoding='utf-8')
    assert 'APOTH_LOCAL_TEST:BOOL=ON' in cache and 'APOTH_WITH_VMP:BOOL=OFF' in cache
    env=environment();env.pop('APOTHEOSIS_AUTOSTART_TRT',None)
    configurations=list((ROOT/'Release').glob('*.ini'))+list((ROOT/'Release/configs').rglob('*.ini'))
    before={str(p):sha(p) for p in configurations}
    image=OUT/'ballistic-stability-native-main.png';log=OUT/'ballistic-stability-native-smoke.log'
    # Real main startup, excluding device workers and optional autostart only.
    # The app renders its MainWindow and exits itself without a login/session.
    with log.open('wb') as stream:
        process=subprocess.Popen([str(exe),'--local-smoke',str(image)],cwd=ROOT/'Release',env=env,
            stdout=stream,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
        try:code=process.wait(timeout=45)
        except subprocess.TimeoutExpired:
            process.terminate();process.wait(timeout=10);raise
    assert code==0,(code,str(log))
    assert image.exists() and image.stat().st_size>10000
    after={str(p):sha(p) for p in list((ROOT/'Release').glob('*.ini'))+list((ROOT/'Release/configs').rglob('*.ini'))}
    assert before==after,'startup smoke changed an existing INI'
    result=dict(status='PASS',mode=state['mode'],exe=str(exe),sha256=sha(exe),bytes=exe.stat().st_size,
        sections=sections,exit_code=code,no_vmp_sdk_import=True,ui_image=str(image),ui_sha256=sha(image),
        existing_ini_unchanged=before,limitations=['Smoke uses the production main path with device workers, live tuning and inference autostart disabled. No game/USB validation.',
            'No APOM content key is fetched in the local build; normal ONNX/engine models are needed for offline inference.'])
    (OUT/'ballistic-stability-native-verification.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps({k:result[k] for k in ['status','mode','bytes','sha256','exit_code']},ensure_ascii=False))


if __name__=='__main__':main()
