"""Observed prediction checks in the retained cache. No device or login IO."""
from pathlib import Path
import hashlib
import json
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,CMAKE,environment

def main():
    work=OUT/"observed-prediction";env=environment();records=[]
    commands=[
        ("build",[CMAKE,"--build",OUT/"ui","--target","observed_prediction_check","observed_prediction_bench","pid_modes_ui_check","pipeline_ui_check","world_logic_check","--parallel","2"]),
        ("controller-config-ui-lan",[OUT/"ui/observed_prediction_check.exe",work/"page.png",ROOT/"shared/qt/style/theme.qss"]),
        ("bench",[OUT/"ui/observed_prediction_bench.exe",work/"final"]),
        ("additional",[OUT/"ui/observed_prediction_bench.exe",work/"additional","extra"]),
        ("pid-ui",[OUT/"ui/pid_modes_ui_check.exe"]),
        ("stats-ui",[OUT/"ui/pipeline_ui_check.exe",work/"stats.png","ballistic"]),
        ("world",[OUT/"ui/world_logic_check.exe"]),
        ("historical",[sys.executable,ROOT/"Apotheosis/tests/controller_dynamics/run_pid_isolation.py"])]
    names=("pid-isolation-build.log","pid-isolation.log","pid-isolation-modes.log")
    prior={OUT/n:(OUT/n).read_bytes() for n in names if (OUT/n).exists()}
    try:
        for name,args in commands:
            log=work/(name+".log")
            with log.open("wb") as stream:
                p=subprocess.run(list(map(str,args)),cwd=ROOT,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=600)
            records.append(dict(name=name,exit_code=p.returncode,log=str(log),sha256=hashlib.sha256(log.read_bytes()).hexdigest()))
            (work/"software-checks.json").write_text(json.dumps(records,indent=2),encoding="utf-8")
            print(name,"PASS" if p.returncode==0 else "FAIL",flush=True)
            if p.returncode:
                print(log.read_text(encoding="utf-8",errors="replace")[-5000:]);return 1
    finally:
        if any(r["name"]=="historical" for r in records):
            for path,data in prior.items():
                (work/path.name).write_bytes(path.read_bytes());path.write_bytes(data)
    return 0
if __name__=="__main__":raise SystemExit(main())
