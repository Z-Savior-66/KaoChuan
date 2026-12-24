"""Verify the UI release against this turn's frozen baseline and retained checks."""
import hashlib,json,re,subprocess,sys,xml.etree.ElementTree as ET
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment
from verify_ballistic_trial_protected import pe_info
WORK=OUT/'nov15-ui-refine'
def read(path):return json.loads(path.read_text(encoding='utf-8-sig'))
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()
def main():
    baseline=read(WORK/'baseline.json');snapshots=read(WORK/'before.json')
    for name,digest in baseline['frozen_files'].items():assert sha(ROOT/name)==digest,('frozen changed',name)
    for name,digest in baseline['ini'].items():assert sha(ROOT/name)==digest,('configuration changed',name)
    for name,digest in snapshots.items():assert sha(WORK/'before'/name)==digest,('snapshot changed',name)
    previous=read(OUT/'nov15-features/validation.json')
    for name,digest in previous['source_hashes'].items():
        if Path(name).as_posix().replace('\\','/') not in snapshots:assert sha(ROOT/name)==digest,('unrelated source changed',name)
    for filename in ['recovered_pid.cpp','target_velocity_observer.h','manual_lead_motion.h','manual_lead_transition.h','follow_compensator.h']:
        name='Apotheosis/src/control/'+filename
        assert sha(ROOT/name)==read(OUT/'nov15-features/before.json')[str(Path(name))],name
    checks=[]
    for filename in ['ui-refine1-checks.json','ui-refine4-checks.json','ui-refine5-checks.json','ui-vectors-final-checks.json']:
        for record in read(OUT/'nov15-features'/filename):
            assert record['exit_code']==0,record
            checks.append(dict(record,sha256=sha(Path(record['log']))))
    for filename in ['windows-render.json','windows-render-vectors-final.json']:
        record=read(WORK/filename);assert record['exit_code']==0 and record['private_desktop']
        checks.append(dict(name=filename,**record))
    (WORK/'software-checks.json').write_text(json.dumps(checks,indent=2),encoding='utf-8')
    rendered=read(WORK/'rendered-pages.json');assert len(rendered)==20
    for name in rendered:assert (WORK/(name+'.png')).stat().st_size>3000
    for name in ['application-shell','prediction-full-layout','offsets-full-layout']:
        tree=ET.parse(WORK/(name+'.svg'));assert tree.getroot().tag.endswith('svg')
    cache=(ROOT/'build/local-release/CMakeCache.txt').read_text(encoding='utf-8-sig')
    assert 'APOTH_LOCAL_TEST:BOOL=OFF' in cache and 'APOTH_WITH_VMP:BOOL=ON' in cache
    cached={}
    for line in cache.splitlines():
        if ':' in line and '=' in line:
            key=line.split(':',1)[0]
            if key in baseline['cached_auth_value_hashes']:cached[key]=hashlib.sha256(line.split('=',1)[1].encode()).hexdigest().upper()
    assert cached==baseline['cached_auth_value_hashes']
    assert read(WORK/'protected-build-status.json')['exit_code']==0
    state=read(ROOT/'build/local-release/vmp/state.json');exe=ROOT/'Release/Apotheosis.exe';native=ROOT/'build/local-release/vmp/Apotheosis.unpacked.exe'
    assert sha(exe)==state['protectedSha256'].upper() and sha(native)==state['nativeSha256'].upper()!=sha(exe)
    project=ROOT/'Apotheosis/client/launcher/protect/apotheosis.vmp'
    assert sha(project)==state['projectSha256'].upper()==baseline['frozen_files'][str(project.relative_to(ROOT))]
    assert sha(Path('D:/Kaochuan/VMProtectSDK/VMProtect_Con.exe'))==state['consoleSha256'].upper()
    sections,imports=pe_info(exe);assert any(name.startswith('.apth') for name in sections)
    assert not any(name.lower().startswith('vmprotectsdk') for name in imports)
    data=native.read_bytes();assert b'[LICENSE] Heartbeat verified' in data and b'[LOCAL_SMOKE]' not in data
    assert 'VMP executable ready:' in (WORK/'protected-build.log').read_text(encoding='utf-8-sig',errors='replace')
    assert sha(ROOT/'Release/ApotheosisModelTool.exe')==baseline['tool_sha256']
    assert sha(Path('D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex'))=='C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F'
    unexpected=WORK/'unexpected-local.png';assert not unexpected.exists();env=environment();env.pop('APOTHEOSIS_AUTOSTART_TRT',None)
    gate=[]
    for attempt in range(10):
        log=WORK/f'denied-final-{attempt}.log';assert not log.exists()
        with log.open('wb') as stream:
            result=subprocess.run([str(exe),'--session-handle','0','--local-smoke',str(unexpected)],cwd=ROOT/'Release',env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=30,creationflags=subprocess.CREATE_NO_WINDOW)
        record=dict(attempt=attempt,exit_code=result.returncode,smoke_image=unexpected.exists(),sha256=sha(exe));gate.append(record)
        (WORK/'gate-checks.json').write_text(json.dumps(gate,indent=2),encoding='utf-8')
        assert result.returncode==0 and not unexpected.exists(),record
    sources={name:sha(ROOT/name) for name in snapshots}
    for name in ['Apotheosis/tests/latency_pipeline/test_ui_refine.inc','Apotheosis/tests/latency_pipeline/render_ui_refine_windows.py',str(Path(__file__).relative_to(ROOT))]:sources[name]=sha(ROOT/name)
    (WORK/'source-hashes.json').write_text(json.dumps(sources,ensure_ascii=False,indent=2),encoding='utf-8')
    assertions=int(re.search(r'PASS (\d+) Nov15',(WORK/'windows-render.log').read_text(encoding='utf-8',errors='replace')).group(1))
    validation=dict(date='2026-11-15',feature='Shared desktop visual system and consolidated prediction/recoil settings',
        status='SOFTWARE_WINDOWS_RENDER_AND_PROTECTED_INVALID_SESSION_GATE_VERIFIED',exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),
        vmp_state=state,sections=sections,imports=imports,software_checks=checks,functional_assertions=assertions,
        retained_full_controller_steps=6300,restored_observed_above_one_steps=1800,historical_pid_steps=27000,historical_observed_steps=2400,historical_assertions=468600,
        rendered_screens=rendered,window_sizes=[[940,600],[1080,720],[1440,900]],
        page_scope='Shared theme/navigation/forms/cards/tabs apply application-wide; detailed structural redesign focused on aim tabs and prediction/recoil. Rendered actual five aim tabs plus AutoCapture/Stats/Target; not every distinct page individually exercised.',
        prediction='One per-scope card: selector, enabled, near enabled, shared response/smoothing, expandable reference sampling and reduction. No edit buttons in XY table. Archived near dynamics retained in files but ignored at runtime and not offered by LAN.',
        recoil='Mode selector and global parameters both in aim offsets tab; embedded recoil has no nested scroll; obsolete factory route removed.',
        figma='Official Figma skill installed. No user design/account or MCP connection; self-designed actual Qt UI. Three SVG layout exports available for import; no native .fig file or cloud link was generated.',
        modeltool_sha256=sha(ROOT/'Release/ApotheosisModelTool.exe'),frozen_files_verified=len(baseline['frozen_files']),ini_hashes=baseline['ini'],cached_auth_hashes_unchanged=True,
        source_hashes=sources,gate_checks=gate,build_entry='build-vmp.ps1',host_shim=str(OUT/'ballistic-axes-protected-host.ps1'),
        limitations=['Windows renders use real production Qt widgets in a layout-equivalent test shell, with runtime publication/device/auth boundaries replaced by fixtures; not a valid-account main session.',
            'No valid online login, live model, USB, game or remote LAN acceptance performed. HTTP loopback and prior software feature checks remain applicable.',
            'This turn does not add performance, optic recognition accuracy, physical latency or A/D hit-rate claims. Prior known motion_timing/Janus Raw-frame and VMP startup history remains recorded.',
            'No launcher, modeltool, server or firmware changes/build/deployment/flashing this turn. Prior rejected cleanup was not retried.'])
    (WORK/'validation.json').write_text(json.dumps(validation,ensure_ascii=False,indent=2),encoding='utf-8')
    index=OUT/'validation.json';validation['previous_validation']=read(index);index.write_text(json.dumps(validation,ensure_ascii=False,indent=2),encoding='utf-8')
    print('PASS shared UI, source/config boundaries, VMP and10 invalid-session gates');print(exe.stat().st_size,sha(exe))
if __name__=='__main__':main()
