"""Check ballistic stability and X/Y lead while preserving the original release evidence."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_requested_features import ROOT, OUT, CMAKE, environment


def main():
    env=environment(); records=[]
    commands=[
        ("build",[CMAKE,"--build",OUT/"ui","--target","ballistic_check","pid_modes_ui_check","pipeline_ui_check","world_logic_check","ballistic_stability_check","--parallel","2"]),
        ("bench",[OUT/"ui/ballistic_stability_check.exe",OUT/"ballistic-stability/final"]),
        ("analysis",[sys.executable,ROOT/"Apotheosis/tests/latency_pipeline/analyze_ballistic_stability.py"]),
        ("controller",[OUT/"ui/ballistic_check.exe",OUT/"ballistic-stability-controls.png",OUT/"ballistic-stability-trace.csv"]),
        ("pid-ui",[OUT/"ui/pid_modes_ui_check.exe"]),
        ("stats-ui",[OUT/"ui/pipeline_ui_check.exe",OUT/"ballistic-stability-stats.png","ballistic"]),
        ("world",[OUT/"ui/world_logic_check.exe"]),
        ("historical",[sys.executable,ROOT/"Apotheosis/tests/controller_dynamics/run_pid_isolation.py"])]
    prior={p:p.read_bytes() for p in (OUT/"pid-isolation-build.log",OUT/"pid-isolation.log",OUT/"pid-isolation-modes.log") if p.exists()}
    historical=False
    try:
        for name,args in commands:
            if name=="historical":historical=True
            log=OUT/("ballistic-stability-"+name+".log")
            with log.open("wb") as stream:
                result=subprocess.run([str(a) for a in args],cwd=ROOT,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=600)
            records.append(dict(name=name,exit_code=result.returncode,log=str(log),sha256=hashlib.sha256(log.read_bytes()).hexdigest().upper()))
            (OUT/"ballistic-stability-checks.json").write_text(json.dumps(records,indent=2),encoding="utf-8")
            print(name,"PASS" if result.returncode==0 else "FAIL",flush=True)
            if result.returncode:
                print(log.read_text(encoding="utf-8",errors="replace")[-5000:]);return 1
    finally:
        if historical:
            for path,data in prior.items():
                (OUT/("ballistic-stability-"+path.name)).write_bytes(path.read_bytes());path.write_bytes(data)
    return 0


if __name__=="__main__":raise SystemExit(main())
