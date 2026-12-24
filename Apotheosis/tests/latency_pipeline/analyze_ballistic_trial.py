"""Report all construction and player-motion simulations, including regressions."""
import csv,hashlib,json,re,statistics
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest().upper()
def main():
    root=OUT/'ballistic-trial';rows=list(csv.DictReader((root/'final/summary.csv').open()))
    old=[r for r in rows if r['version']=='0'];new=[r for r in rows if r['version']=='1'];assert len(old)==len(new)==228
    aggregate={}
    for name,indices in [('same_numeric_strength',range(54)),('matched_prediction_time',range(54,108)),('p_ff_grid',range(108,180)),('delay_and_inheritance_stress',range(180,228))]:
        aggregate[name]={}
        for label,data in [('previous',old),('trial',new)]:
            group=[data[i] for i in indices]
            aggregate[name][label]=dict(mean_rms=statistics.mean(float(x['rms']) for x in group),lost_frames=sum(int(x['lost']) for x in group))
    assert not any(int(r['lost']) for r in new)
    assert float(new[57]['lead_std'])<.85*float(old[57]['lead_std'])
    assert float(new[57]['rms'])<float(old[57]['rms'])+.5
    # The discarded point-velocity FF candidates must not remain in production.
    reference=[r for r in csv.DictReader((root/'without-point-ff.csv').open()) if r['version']=='1']
    for a,b in zip(new,reference):
        for field in ['rms','lead_std','lost']:assert a[field]==b[field],(a['case'],field)
    regressions=[dict(case=x['case'],previous=float(old[i]['rms']),trial=float(x['rms']),inheritance=x['inheritance'],delay=x['actual_delay'])
        for i,x in enumerate(new) if float(x['rms'])>max(float(old[i]['rms'])*1.2,float(old[i]['rms'])+1)]
    text=(OUT/'ballistic-trial-controller.log').read_text(encoding='utf-8')
    builds=[dict(fps=int(a),previous_ms=float(b),trial_ms=float(c)) for a,b,c in re.findall(r'BUILD90 fps=(\d+) old_ms=([\d.]+) new_ms=([\d.]+)',text)]
    assert len(builds)==4 and all(r['trial_ms']<=r['previous_ms'] for r in builds)
    result=dict(date='2026-11-13',paired_scenes=228,aggregate=aggregate,build90=builds,regressions=regressions,
        selected={str(i):dict(previous=old[i],trial=new[i]) for i in [3,4,5,57,58,59]},
        limitations=['All trajectories, noise, rendering, delay and projectile inheritance are synthetic assumptions, not game measurements.',
            'Matched-time cases use separately initialized strengths to compare the same nominal lead. Same-number cases intentionally differ in forecast amplitude.',
            'Continuous player translation remains inseparable from target motion in the available observations. Some delay/inheritance cases regress; all are retained.',
            'Full and quarter point-velocity FF experiments caused instability under mismatch and were rejected; final output uses the original FF input.'])
    (root/'analysis.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    fig,axes=plt.subplots(2,1,figsize=(10,6),layout='constrained')
    for version,label,color in [('old','Previous','#c34c3b'),('new','Trial','#16816a')]:
        for axis,case in zip(axes,[57,59]):
            data=list(csv.DictReader((root/f'final/case-{case}-{version}.csv').open()))
            axis.plot([float(x['time']) for x in data],[float(x['lead']) for x in data],label=label,color=color,lw=1)
    axes[0].set_title('Same nominal lead: position + height noise');axes[1].set_title('Same nominal lead: brief simulated player movement pulse')
    for axis in axes:axis.set_ylabel('Lead (px)');axis.grid(alpha=.2);axis.legend();axis.set_xlim(0,7)
    axes[1].set_xlabel('Simulation time (s)');fig.suptitle('Synthetic construction comparison; not measured game accuracy')
    fig.savefig(root/'comparison.png',dpi=150);plt.close(fig)
    records=json.loads((OUT/'ballistic-trial-checks.json').read_text())
    assert len(records)==7 and all(r['exit_code']==0 and sha(Path(r['log']))==r['sha256'] for r in records)
    count=int(re.search(r'PASS ballistic trial: (\d+) checks',text).group(1))
    assert 'PASS 10800 exact prior-release' in text and 'PASS fixed no-prediction tracking' in text
    source=[p for p in (ROOT/'Apotheosis/src/control').iterdir() if p.suffix in {'.cpp','.h'}]
    source += [ROOT/'Apotheosis'/p for p in ['src/config/config.cpp','qt_ui/widgets/AimControllerFile.h','qt_ui/widgets/BallisticControls.h',
        'qt_ui/pages/AimSettingsPage.cpp','qt_ui/remote/LanTuningServer.cpp','tests/latency_pipeline/test_ballistic_trial.cpp',
        'tests/latency_pipeline/ballistic_trial_bench.cpp','tests/latency_pipeline/run_ballistic_trial.py','tests/latency_pipeline/analyze_ballistic_trial.py']]
    snapshot=json.loads((root/'reference/snapshot.json').read_text())
    assert sha(ROOT/'Apotheosis/src/control/recovered_pid.cpp')==snapshot['recovered_pid.cpp']
    software=dict(date='2026-11-13',feature='Continuous ballistic construction trial',ballistic_checks=count,paired_scenes=228,checks=records,
        analysis=result,sources=[dict(path=str(p.relative_to(ROOT)),sha256=sha(p)) for p in source],
        original_pid_cpp_unchanged=True,old_controller_steps=10800,zero_prediction_parity=True)
    (OUT/'ballistic-trial-software-validation.json').write_text(json.dumps(software,ensure_ascii=False,indent=2),encoding='utf-8')
    print(json.dumps(dict(checks=count,scenes=228,aggregate=aggregate,regressions=len(regressions)),ensure_ascii=False))

if __name__=='__main__':main()
