"""Verify the trained classifier, immutable sources, native embedding and VMP delivery."""
from pathlib import Path
import hashlib,json,re,subprocess,sys,concurrent.futures
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment
from verify_ballistic_trial_protected import pe_info
WORK=OUT/'nov19-optic-model';DATA=Path('D:/Kaochuan/图/optic_training_20261119')
def read(p):return json.loads(p.read_text(encoding='utf-8-sig'))
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()
def main():
    baseline=read(WORK/'baseline.json');before=read(WORK/'before.json')
    for name,digest in baseline['frozen_files'].items():assert sha(ROOT/name)==digest,('frozen',name)
    for name,digest in baseline['controls'].items():assert sha(ROOT/name)==digest,('PID/control changed',name)
    for name,digest in baseline['ini'].items():assert sha(ROOT/name)==digest,('user INI changed',name)
    for name,digest in before.items():assert sha(WORK/'before'/name)==digest,('snapshot changed',name)
    for name,digest in read(WORK/'source-hashes-before-protected-final.json').items():
        if name!='AGENTS.md':assert sha(ROOT/name)==digest,('source changed after build',name)
    selected=read(DATA/'reports/release_selection_v3.json');model=ROOT/'Apotheosis/qt_ui/assets/optic_shape.onnx'
    assert sha(model)==selected['sha256']==sha(DATA/'models/optic_shape_v3.onnx')
    labelled=read(DATA/'reports/labelled_manifest_v3.json');tr=[r for r in labelled if r['split']=='train'];hold=[r for r in labelled if r['split'] in ['val','test']]
    assert not {r['group'] for r in tr}&{r['group'] for r in hold}
    for row in tr:assert not any(row['source']==r['source'] and abs(row['timestamp']-r['timestamp'])<12 for r in hold),('temporal leak',row['id'])
    for a,b in [('train','val'),('train','test'),('val','test')]:assert not {r['sha256'] for r in labelled if r['split']==a}&{r['sha256'] for r in labelled if r['split']==b},'byte duplicate across splits'
    originals=[json.loads(line) for line in (DATA/'reports/source_manifest.jsonl').read_text(encoding='utf-8').splitlines()]
    def verify_source(row):
        assert sha(Path(row['path'])).lower()==row['sha256'],('original image changed',row['path'])
        if 'original_label_path' in row:assert sha(Path(row['original_label_path'])).lower()==row['original_label_sha256'],('original label changed',row['original_label_path'])
    with concurrent.futures.ThreadPoolExecutor(6) as pool:list(pool.map(verify_source,originals))
    print('PASS original images/labels, group split, 12-second boundary purge and byte-duplicate isolation',flush=True)
    checks=[]
    for name in ['attempt3-checks.json','lifecycle-checks.json','baseline-compile-checks.json']:
        for record in read(WORK/name):assert record['exit_code']==0,record;checks.append(dict(record,sha256=sha(Path(record['log']))))
    cpp=read(WORK/'lifecycle-cpp-model.json');test=read(DATA/'reports/final_test_v3.json');old=read(WORK/'legacy-comparison.json')
    assert cpp['input_max_abs_error']==0 and cpp['output_max_abs_error']<2e-4
    assert cpp['correct_raw']==107 and cpp['frames']==112
    assert cpp['worker_accepted']==test['known_predictions'] and cpp['worker_correct']==test['correct_known']
    assert cpp['resource_bytes']==model.stat().st_size
    (WORK/'software-checks.json').write_text(json.dumps(checks,indent=2),encoding='utf-8')
    assert read(WORK/'protected-build-status.json')['exit_code']==0
    cache=(ROOT/'build/local-release/CMakeCache.txt').read_text(encoding='utf-8-sig');assert 'APOTH_LOCAL_TEST:BOOL=OFF' in cache and 'APOTH_WITH_VMP:BOOL=ON' in cache
    cached={}
    for line in cache.splitlines():
        if ':' in line and '=' in line:
            key=line.split(':',1)[0]
            if key in baseline['cached_auth_value_hashes']:cached[key]=hashlib.sha256(line.split('=',1)[1].encode()).hexdigest().upper()
    assert cached==baseline['cached_auth_value_hashes']
    state=read(ROOT/'build/local-release/vmp/state.json');exe=ROOT/'Release/Apotheosis.exe';native=ROOT/'build/local-release/vmp/Apotheosis.unpacked.exe'
    assert sha(exe)==state['protectedSha256'].upper() and sha(native)==state['nativeSha256'].upper()!=sha(exe)
    assert sha(ROOT/'Apotheosis/client/launcher/protect/apotheosis.vmp')==state['projectSha256'].upper()
    assert sha(Path('D:/Kaochuan/VMProtectSDK/VMProtect_Con.exe'))==state['consoleSha256'].upper()
    sections,imports=pe_info(exe);assert any(s.startswith('.apth') for s in sections);assert not any(s.lower().startswith('vmprotectsdk') for s in imports)
    native_bytes=native.read_bytes();assert b'[LICENSE] Heartbeat verified' in native_bytes and b'[LOCAL_SMOKE]' not in native_bytes
    # Verify the actual Qt resource bytes are linked into the native artifact.
    sources=list((ROOT/'build/local-release/Apotheosis').rglob('qrc_optic_model.cpp'));assert len(sources)==1,sources
    generated=sources[0].read_text(encoding='utf-8-sig');m=re.search(r'static const unsigned char qt_resource_data\[\] = \{([\s\S]*?)\n\};',generated);assert m
    body=re.sub(r'//[^\n]*','',m[1]);resource=bytes(int(v,16) for v in re.findall(r'0x([0-9a-fA-F]{1,2})',body));offset=native_bytes.find(resource);assert offset>=0 and len(resource)>1000000
    assert sha(ROOT/'Release/ApotheosisModelTool.exe')==baseline['tool_sha256']
    assert sha(Path('D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex'))=='C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F'
    assert sha(ROOT/'Release/onnxruntime.dll')==sha(Path('D:/Kaochuan/tool/packages/Microsoft.ML.OnnxRuntime.1.22.0/runtimes/win-x64/native/onnxruntime.dll'))
    print('PASS selected model linked into authenticated VMP native artifact and retained runtime',flush=True)
    env=environment();env.pop('APOTHEOSIS_AUTOSTART_TRT',None);unexpected=WORK/'unexpected-local.png';assert not unexpected.exists();gates=[]
    for attempt in range(10):
        log=WORK/f'denied-final-{attempt}.log';assert not log.exists()
        with log.open('wb') as stream:p=subprocess.run([str(exe),'--session-handle','0','--local-smoke',str(unexpected)],cwd=ROOT/'Release',env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=30,creationflags=subprocess.CREATE_NO_WINDOW)
        row=dict(attempt=attempt,exit_code=p.returncode,local_smoke_image=unexpected.exists(),sha256=sha(exe));gates.append(row);(WORK/'gate-checks.json').write_text(json.dumps(gates,indent=2),encoding='utf-8');assert p.returncode==0 and not unexpected.exists(),row
    paths=[n for n in before if n!='AGENTS.md']+['Apotheosis/src/runtime/optic_shape_model.h','Apotheosis/qt_ui/assets/optic_model.qrc','Apotheosis/qt_ui/assets/optic_shape.onnx','Apotheosis/tests/latency_pipeline/test_optic_shape.cpp','Apotheosis/tests/latency_pipeline/prepare_optic_shape_fixtures.py','Apotheosis/tests/latency_pipeline/run_optic_shape.py',str(Path(__file__).relative_to(ROOT))]
    hashes={name:sha(ROOT/name) for name in paths};(WORK/'source-hashes.json').write_text(json.dumps(hashes,indent=2),encoding='utf-8')
    result=dict(date='2026-11-19',feature='Built-in grayscale frame-shape optic classifier and independently grouped dataset',status='TRAINED_MODEL_SOFTWARE_AND_PROTECTED_STARTUP_GATE_VERIFIED_LIVE_GAME_PENDING',exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),model_sha256=sha(model),model_bytes=model.stat().st_size,model_task='Image-level five-family classification plus unknown; no full-image detection boxes',classes={0:'1x',1:'round_holo12',2:'2x',3:'variable24',4:'3x',5:'unknown_or_nonADS'},
        training=dict(reviewed_frames=716,unresolved_initial=18,extra_development_unresolved=1,pseudo_train_added=486,pseudo_boundary_removed=11,split_counts={s:sum(r['split']==s for r in labelled) for s in ['train','val','test','purged']},original_images_verified=len(originals),original_label_files_verified=sum('original_label_path' in r for r in originals),original_enemy_labels_never_used_as_optics=True),
        test=test,cpp_runtime=cpp,legacy_single_frame_comparison=old,software_checks=checks,vmp_state=state,gate_checks=gates,sections=sections,imports=imports,native_resource=dict(generated_cpp=str(sources[0]),payload_bytes=len(resource),native_offset=offset,sha256=hashlib.sha256(resource).hexdigest().upper()),frozen_files_verified=len(baseline['frozen_files']),control_files_unchanged=len(baseline['controls']),retained_ini_hashes=baseline['ini'],cached_auth_hashes_unchanged=True,modeltool_sha256=baseline['tool_sha256'],source_hashes=hashes,build_entry='build-vmp.ps1',host_shim=str(OUT/'ballistic-axes-protected-host.ps1'),
        limitations=['112 grouped holdout images, including only6 holo12 images; reused after correcting a pseudo-label boundary leak. Not a fresh blind test or live accuracy claim. Checkpoints and thresholds selected with development validation, not holdout metrics.',
            'RGB permutations leave the learned input identical; central square/cross is masked. Peripheral ablation supports reliance on peripheral information but does not prove use of only black frame pixels. Legacy sniper structure still uses its existing color-adaptive path.',
            'Five trained families only; 6x and4-8 remain in the prior conservative structural path. Uncertain/incomplete geometry pauses scope forecast and retains ordinary follow. No perfect recognition or forever update-free guarantee.',
            'CPU/NV12 and full asynchronous worker exercised with real recorded frames; no live capture card/USB/game, real account online login or encrypted model inference acceptance.',
            'No person detector/PID, original data, launcher/modeltool/server/firmware change or deployment/flashing. Prior refused cleanup not retried. Prior motion_timing/Janus Raw-frame and historical VMP startup anomalies remain recorded.',
            'Initial Unicode OpenCV path loading, numpy bool fixture serialization, missing test GpuImage header and cached helper ORT loading failures preserved. Test harness explicitly loads the Release runtime; the exact initial 0xC000007B cause is not uniquely established. First protected artifact superseded for safer worker/session teardown, not delivered as final.'])
    (WORK/'validation.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    index=OUT/'validation.json';result['previous_validation']=read(index);index.write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    print('PASS all10 protected invalid-session gates; main',exe.stat().st_size,sha(exe),flush=True)
if __name__=='__main__':main()
