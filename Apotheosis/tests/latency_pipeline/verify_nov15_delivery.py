"""Verify requested feature delivery and retained authentication boundaries."""
from pathlib import Path
import hashlib,json,re,subprocess,sys,csv,collections
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,environment
from verify_ballistic_trial_protected import pe_info
WORK=OUT/'nov15-features'
def read(path):return json.loads(path.read_text(encoding='utf-8-sig'))
def sha(path):return hashlib.sha256(path.read_bytes()).hexdigest().upper()
def main():
    before=read(WORK/'protected-before.json')
    exception='Apotheosis\\client\\modeltool\\main.cpp'
    for name,digest in before['frozen_files'].items():
        if name!=exception:assert sha(ROOT/name)==digest,name
    for name,digest in before['ini'].items():assert sha(ROOT/name)==digest,name
    snapshots=read(WORK/'before.json')
    for name,digest in snapshots.items():assert sha(WORK/'before'/name)==digest,('snapshot changed',name)
    for name in ['recovered_pid.cpp','target_velocity_observer.h','manual_lead_motion.h','manual_lead_transition.h','follow_compensator.h']:
        key=str(Path('Apotheosis/src/control')/name);assert sha(ROOT/key)==snapshots[key],name
    checks=[]
    for index in ['complete17-checks.json','stats18-checks.json']:
        for record in read(WORK/index):
            assert record['exit_code']==0,record
            record=dict(record,sha256=sha(Path(record['log'])));checks.append(record)
    (WORK/'software-checks.json').write_text(json.dumps(checks,indent=2),encoding='utf-8')
    cache=(ROOT/'build/local-release/CMakeCache.txt').read_text(encoding='utf-8-sig')
    assert 'APOTH_LOCAL_TEST:BOOL=OFF' in cache and 'APOTH_WITH_VMP:BOOL=ON' in cache
    values={}
    for line in cache.splitlines():
        if ':' in line and '=' in line:
            key=line.split(':',1)[0]
            if key in before['cached_auth_value_hashes']:values[key]=hashlib.sha256(line.split('=',1)[1].encode()).hexdigest().upper()
    assert values==before['cached_auth_value_hashes']
    assert read(WORK/'protected-build-status.json')['exit_code']==0
    state=read(ROOT/'build/local-release/vmp/state.json');exe=ROOT/'Release/Apotheosis.exe';native=ROOT/'build/local-release/vmp/Apotheosis.unpacked.exe'
    assert sha(exe)==state['protectedSha256'].upper() and sha(native)==state['nativeSha256'].upper()!=sha(exe)
    project=ROOT/'Apotheosis/client/launcher/protect/apotheosis.vmp'
    assert sha(project)==state['projectSha256'].upper()==before['frozen_files'][str(project.relative_to(ROOT))]
    assert sha(Path('D:/Kaochuan/VMProtectSDK/VMProtect_Con.exe'))==state['consoleSha256'].upper()
    sections,imports=pe_info(exe);assert any(s.startswith('.apth') for s in sections)
    assert not any(s.lower().startswith('vmprotectsdk') for s in imports)
    data=native.read_bytes();assert b'[LICENSE] Heartbeat verified' in data and b'[LOCAL_SMOKE]' not in data
    assert 'VMP executable ready:' in (WORK/'protected-build.log').read_text(encoding='utf-8-sig',errors='replace')
    modeltool=read(ROOT/'build/local-release/vmp/modeltool/verification.json')
    assert modeltool['gui']['restored_fields']==7 and modeltool['gui']['token_dpapi_no_plaintext']
    tool=ROOT/'Release/ApotheosisModelTool.exe';assert sha(tool)==modeltool['artifact']['protected_sha256']
    assert sha(ROOT/'Apotheosis/client/modeltool/main.cpp')==modeltool['artifact']['source_sha256']
    assert sha(Path('D:/Kaochuan/tool/janus-maintenance/build/firmware/obj/Janus1.26.hex'))=='C3D8503711EDDD12AF0CEB9DEE3AC84A17F55AD7C724A18B66886B5408102D9F'
    unexpected=WORK/'unexpected-local.png';assert not unexpected.exists();env=environment();env.pop('APOTHEOSIS_AUTOSTART_TRT',None)
    gate=[]
    for attempt in range(10):
        log=WORK/f'denied-final-{attempt}.log';assert not log.exists()
        with log.open('wb') as stream:
            result=subprocess.run([str(exe),'--session-handle','0','--local-smoke',str(unexpected)],cwd=ROOT/'Release',env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=30,creationflags=subprocess.CREATE_NO_WINDOW)
        item=dict(attempt=attempt,exit_code=result.returncode,smoke_image=unexpected.exists(),sha256=sha(exe));gate.append(item)
        (WORK/'gate-checks.json').write_text(json.dumps(gate,indent=2),encoding='utf-8')
        assert result.returncode==0 and not unexpected.exists(),item
    sources={name:sha(ROOT/name) for name in snapshots if sha(ROOT/name)!=snapshots[name]}
    for name in ['Apotheosis/CMakeLists.txt','Apotheosis/client/modeltool/settings_store.h','Apotheosis/src/runtime/optic_recognition.cpp','Apotheosis/src/runtime/optic_recognition.h','Apotheosis/src/control/optic_matcher.h','Apotheosis/src/control/optic_prototypes.h','Apotheosis/src/control/optic_scope_state.h','Apotheosis/src/control/target_switch_delay.h','Apotheosis/src/model_crypto/protected_engine_cache.h','Apotheosis/src/macro/profile_conditions.h','Apotheosis/src/runtime/log_policy.h','Apotheosis/qt_ui/widgets/AimOffsetEditor.h','Apotheosis/qt_ui/widgets/HoverHelp.h','Apotheosis/qt_ui/widgets/MacroShareCode.h','Apotheosis/qt_ui/widgets/UpdateNotice.h','Apotheosis/tests/latency_pipeline/test_nov15_features.cpp','Apotheosis/tests/latency_pipeline/run_nov15_features.py','Apotheosis/tests/latency_pipeline/optic_probe.cpp','Apotheosis/tests/latency_pipeline/generate_optic_prototypes.py',str(Path(__file__).relative_to(ROOT))]:sources[name]=sha(ROOT/name)
    (WORK/'source-hashes.json').write_text(json.dumps(sources,ensure_ascii=False,indent=2),encoding='utf-8')
    rows=list(csv.DictReader((WORK/'complete17-optic.csv').open()))
    wrong=[r for r in rows if r['kind'] not in ['0','9',r['expected']]];assert not wrong
    construction={size:dict(total=sum(r['crop']==size for r in rows),recognized=sum(r['crop']==size and r['kind']==r['expected'] for r in rows)) for size in ['416x320','640x480','640x640']}
    functional=(WORK/'complete17-nov15_features_check.log').read_text(encoding='utf-8',errors='replace')
    assertions=int(re.search(r'PASS (\d+) Nov15',functional).group(1))
    result=dict(date='2026-11-15',feature='Predictive PID, reticle optics, aimpoint unit modes and requested workflow fixes',
        status='SOFTWARE_AND_PROTECTED_INVALID_SESSION_GATE_VERIFIED_LIVE_SESSION_PENDING',
        exe=str(exe),size=exe.stat().st_size,sha256=sha(exe),modeltool_exe=str(tool),modeltool_size=tool.stat().st_size,modeltool_sha256=sha(tool),
        vmp_state=state,modeltool_verification=modeltool,sections=sections,imports=imports,software_checks=checks,source_hashes=sources,
        functional_assertions=assertions,retained_full_controller_steps=6300,restored_observed_above_one_steps=1800,historical_pid_steps=27000,historical_observed_steps=2400,historical_assertions=468600,
        selectable_algorithms={'classic':2,'observed_scalar_lead':1,'predictive_observed':4},retired_ids=[0,3],
        optic=dict(construction=construction,corpus_cases=len(rows),wrong_supported_classes=0,perturbed_correct=sum('variant' in r['crop'] and r['kind']==r['expected'] for r in rows),perturbed_total=sum('variant' in r['crop'] for r in rows),
            algorithm='Color-coherent structural match, conservative score/margin, connected sniper endpoints, three distinct observations, bounded asynchronous CPU worker',
            dataset_scope='Construction references and the perturbation/rejection corpus were also used during tuning; not blind or live accuracy validation. Only phone video90s label confirmed by user; phone images are rejection robustness cases, not raw capture positives.',
            unconfirmed_policy='Pause only scope forecast; retain ordinary PF tracking. Cropped sniper endpoints remain ambiguous. Fixed6 versus variable4-8 requires visible discriminative endpoints.',
            variable_default='low magnification until an enabled and bound game zoom-key edge; same-family recognition does not reset toggled state'),
        model_cache=dict(current_account_protected=True,source_authorized_before_cache=True,source_gpu_trt_options_fingerprint=True,component_roundtrip_corruption_replacement_tested=True,real_trt_build_or_cache_hit_tested=False),
        modeltool_settings=dict(token_windows_current_account_dpapi=True,plain_token_key_removed=True,hidden_gui_fields_saved_and_reopened=7,no_registration_or_grant_actions=True),
        xy_offsets=dict(units=['box ratio','detection-image pixels from box center'],x_positive='right',y_positive='up',unit_values_saved_independently=True,legacy_default='ratio'),
        gate_checks=gate,frozen_files_verified=len(before['frozen_files'])-1,authorized_frozen_exception=exception,retained_ini_hashes=before['ini'],cached_auth_value_hashes_unchanged=True,
        build_entry='build-vmp.ps1',host_shim=str(OUT/'ballistic-axes-protected-host.ps1'),initial_build_failure=read(WORK/'protected-build-first-status.json'),bom_repair=read(WORK/'bom-repair.json'),
        limitations=['No valid-account online login, live model/TRT engine cache hit, hardware/USB/game or remote LAN session was exercised. HTTP transport used real loopback; UI publication/device-status boundaries used fixtures.',
            'Optic matching cannot recover hardware-cropped geometry and is not guaranteed across every skin/color/lighting/game version. Incomplete confidence yields unconfirmed; no claim of perfect recognition.',
            'Trigger forecast displacement is used only for the currently associated aim target or a world-verified same entity. An unrelated independently selected trigger target never borrows another target forecast.',
            'No new live accuracy, physical latency, A/D or bullet-velocity inheritance improvement is claimed. Original controller sources and historical numeric assertions remain preserved.',
            'Known prior motion_timing and Janus Raw-frame failures were not rerun or hidden. Prior rejected cleanup was not retried. No launcher/server/firmware build, deployment or flashing occurred.'])
    (WORK/'validation.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    index=OUT/'validation.json';previous=read(index);result['previous_validation']=previous
    index.write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    print('PASS protected artifacts, retained authentication/config hashes, feature checks and10 consecutive invalid-session gates')
    print('Main',exe.stat().st_size,sha(exe));print('ModelTool',tool.stat().st_size,sha(tool))
if __name__=='__main__':main()
