"""Summarize every paired result, including regressions and target loss."""
import csv
import json
import statistics
from pathlib import Path

ROOT=Path(__file__).resolve().parents[3]
OUT=ROOT/"build/local-release/pipeline-checks/observed-prediction"
def pairs(folder):
    rows=list(csv.DictReader((OUT/folder/"summary.csv").open()))
    return [(rows[i],rows[i+1]) for i in range(0,len(rows),2)]
def summarize(items):
    return dict(cases=len(items),old_mean_rms=statistics.mean(float(a["rms"]) for a,b in items),
        new_mean_rms=statistics.mean(float(b["rms"]) for a,b in items),
        old_lost_frames=sum(int(a["lost"]) for a,b in items),new_lost_frames=sum(int(b["lost"]) for a,b in items),
        regressions_over_point1px=[dict(case=a["case"],old=a,new=b) for a,b in items if float(b["rms"])>float(a["rms"])+.1],
        newly_losing_cases=[dict(case=a["case"],old=a,new=b) for a,b in items if int(a["lost"])==0 and int(b["lost"])>0])
def main():
    final=pairs("final");extra=pairs("additional")
    groups={}
    for name,lo,hi in [("main",0,225),("delay_gain_stress",225,297),("frequency_scan",297,315),
                       ("horizontal_player_motion",315,323),("new_Y_vs_old_without_Y",323,331),("one_second_flight",331,334)]:
        groups[name]=summarize(final[lo:hi])
    a,b=final[151]
    result=dict(scope="Synthetic full controller with delayed images, quantized mouse feedback and a 2D projectile model; not live game measurements.",
        selected_candidate="Split lead with 60/120/200ms fits, innovation/noise weighting and a joint camera/model-disagreement bridge to original response.",
        tuned_cases=334,additional_cases=44,groups=groups,additional=summarize(extra),
        example=dict(case=a["case"],old=a,new=b),
        important_limits=[
            "The Y feature is compared to an old controller without Y lead; those rows do not isolate filter quality.",
            "Extreme timing/gain settings retain target loss. All losses and regressions are retained.",
            "The additional 44 settings were run after candidate selection; the 334 tuning settings were reused during development.",
            "The original half-box strength mapping is preserved at steady motion; long 1s flights can still need more lead than this mapping supplies.",
            "No real player translation velocity or projectile inheritance was identified from A/D keys.",
            "No real game, model, USB or credentialed login session was tested."])
    (OUT/"analysis.json").write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding="utf-8")
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    traces=[]
    for version in ("old","new"):
        traces.append(list(csv.DictReader((OUT/"final"/f"case-151-{version}.csv").open())))
    fig,axes=plt.subplots(2,1,figsize=(10,5.5),sharex=True)
    for rows,label in zip(traces,("Original observed lead","Split prediction trial")):
        chosen=[r for r in rows if 2<=float(r["time"])<=3.2]
        t=[float(r["time"]) for r in chosen]
        axes[0].plot(t,[float(r["lead"]) for r in chosen],label=label,linewidth=1.2)
        axes[1].plot(t,[float(r["intercept_error"]) for r in chosen],label=label,linewidth=1.2)
    axes[0].set_ylabel("Applied lead (px)");axes[1].set_ylabel("Future intercept error (px)");axes[1].set_xlabel("Simulation time (s)")
    axes[0].legend();fig.suptitle("Synthetic constant target velocity + detector noise; strength 3")
    for axis in axes:axis.grid(alpha=.2)
    fig.tight_layout();fig.savefig(OUT/"comparison.png",dpi=160);plt.close(fig)
    for name,group in groups.items():
        print(name,group["cases"],round(group["old_mean_rms"],3),round(group["new_mean_rms"],3),
              "loss",group["old_lost_frames"],group["new_lost_frames"],
              "regressions",len(group["regressions_over_point1px"]),"new_loss_cases",len(group["newly_losing_cases"]))
    print("additional",len(extra),result["additional"]["old_lost_frames"],result["additional"]["new_lost_frames"])
if __name__=="__main__":main()
