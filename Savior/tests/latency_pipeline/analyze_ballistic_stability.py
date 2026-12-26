"""Summarize every synthetic case, including regressions and target losses."""
import csv
import json
from pathlib import Path
import statistics
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_requested_features import OUT


def main():
    root=OUT/'ballistic-stability'
    rows=list(csv.DictReader((root/'final/summary.csv').open()))
    old=[r for r in rows if r['version']=='0'];new=[r for r in rows if r['version']=='1']
    assert len(old)==len(new)==472
    baseline=[r for r in csv.DictReader((root/'baseline/summary.csv').open()) if r['version']=='0']
    metrics=['rms','p95','lead_std','lead_bias','step_p95','tail','velocity_rms','lead_rms','lost','frames']
    for a,b in zip(old[:364],baseline):
        assert a['case']==b['case']
        for field in metrics:assert a[field]==b[field],(a['case'],field,a[field],b[field])
    aggregate={}
    groups={'training':range(364),'post_selection_x':range(364,418),'post_selection_y':range(418,472)}
    for name,indices in groups.items():
        aggregate[name]={}
        for version,data in [('previous',old),('current',new)]:
            subset=[data[i] for i in indices]
            aggregate[name][version]=dict(cases=len(subset),mean_rms=statistics.mean(float(r['rms']) for r in subset),
                maximum_rms=max(float(r['rms']) for r in subset),cases_with_loss=sum(int(r['lost'])>0 for r in subset),
                lost_frames=sum(int(r['lost']) for r in subset),scored_frames=sum(int(r['frames']) for r in subset))
    # Acceptance for observable straight-motion stability, separate from unknown
    # future turns and deliberately incorrect actuator models.
    assert float(new[75]['lead_std'])<.5*float(old[75]['lead_std'])
    assert float(new[75]['rms'])<.7*float(old[75]['rms'])
    assert float(new[81]['rms'])<.5
    assert all(int(r['lost'])==0 and float(r['rms'])<20 for r in new[364:])
    regressions=[dict(case=r['case'],old_rms=float(old[i]['rms']),new_rms=float(r['rms']),
        motion=int(r['motion']),delay=float(r['actual_delay']),lost=int(r['lost'])) for i,r in enumerate(new[:364])
        if float(r['rms'])>max(1.25*float(old[i]['rms']),float(old[i]['rms'])+1)]
    losses=[r for r in new if int(r['lost'])]
    selected={str(i):{'previous':old[i],'current':new[i]} for i in [72,73,74,75,76,78,79,81,84,90,96,102,188,200]}
    history=[]
    for path in sorted(root.glob('*/summary.csv')):
        data=[r for r in csv.DictReader(path.open()) if r['version']=='1'][:364]
        if not data:continue
        history.append(dict(experiment=path.parent.name,cases=len(data),mean_rms=statistics.mean(float(r['rms']) for r in data),
            cases_with_loss=sum(int(r['lost'])>0 for r in data),far_noise_rms=float(data[75]['rms']),
            far_noise_lead_std=float(data[75]['lead_std']),one_second_sine_rms=float(data[84]['rms'])))
    with (root/'tuning-history.csv').open('w',newline='') as f:
        writer=csv.DictWriter(f,fieldnames=list(history[0]));writer.writeheader();writer.writerows(history)
    result=dict(status='SOFTWARE_ACCEPTANCE_PASSED_WITH_REPORTED_STRESS_LIMITS',paired_cases=472,
        calibration_ms=10,long_flight_s=1,training_old_baseline_exact=True,aggregate=aggregate,selected=selected,
        regressions=regressions,losses=losses,
        selection='Internal coefficients selected on training scenes and existing transient regression tests. Additional scenes were rerun after restoring the required brief-disturbance response; they are post-selection validation, not a pristine blind holdout.',
        limitations=['Synthetic constant pixel/count camera, configured target shape and motion; no recorded detector/control stream or live-game hit measurement.',
            'The 1 s future position after an unannounced reversal cannot be inferred perfectly from past frames. Some turning scores regress; all are retained.',
            'Actual delay, image age, rendering cadence and calibration mismatch are independent simulated inputs, not measured values from the video.',
            'Own movement relative to target, ballistic gravity, pose/zoom ambiguity and actual per-weapon flight curves are not identified.'])
    (root/'analysis.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    fig,axes=plt.subplots(2,1,figsize=(11,7),sharex=True,layout='constrained')
    for version,label,color in [('old','Previous release','#cb4d3e'),('new','Current','#16816a')]:
        trace=list(csv.DictReader((root/f'final/case-75-{version}.csv').open()))
        t=[float(r['time']) for r in trace]
        axes[0].plot(t,[float(r['lead']) for r in trace],label=label,color=color,lw=1.2)
        axes[1].plot(t,[float(r['intercept_error']) for r in trace],label=label,color=color,lw=1.2)
    axes[0].axhline(80,color='black',ls='--',lw=.8,label='Synthetic ideal lead: 80 px')
    axes[1].axhline(0,color='black',ls='--',lw=.8)
    axes[0].set_ylabel('Lead (px)');axes[1].set_ylabel('Future intercept error (px)');axes[1].set_xlabel('Simulation time (s)')
    for axis in axes:axis.grid(alpha=.2);axis.set_xlim(0,8);axis.legend(loc='upper right')
    fig.suptitle('Synthetic 1 s flight / 10 ms calibration / position + height noise\nProduction controller and delayed, quantized actuator; not a live-game measurement',fontsize=12)
    fig.savefig(root/'comparison.png',dpi=160);plt.close(fig)
    print(json.dumps(aggregate,indent=2))
    print('PASS 472 paired cases summarized; all regressions and loss frames retained')


if __name__=='__main__':main()
