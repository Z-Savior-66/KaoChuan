"""Range 100, reference sampling and retired-algorithm checks; no real devices."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,CMAKE,environment

def main():
    work=OUT/"prediction-sampling";env=environment();records=[]
    history=(ROOT/"Apotheosis/tests/controller_dynamics/test_pid_modes.cpp").read_text(encoding="utf-8")
    (work/"retained_history.inc").write_text(history[:history.index("\nint main(){")],encoding="utf-8")
    commands=[
        ("build",[CMAKE,"--build",OUT/"ui","--target","prediction_sampling_check","prediction_history_check","pid_modes_ui_check","pipeline_ui_check","world_logic_check","--parallel","2"]),
        ("functional",[OUT/"ui/prediction_sampling_check.exe",work/"page.png",ROOT/"shared/qt/style/theme.qss"]),
        ("history",[OUT/"ui/prediction_history_check.exe"]),
        ("pid-ui",[OUT/"ui/pid_modes_ui_check.exe"]),
        ("stats",[OUT/"ui/pipeline_ui_check.exe",work/"stats.png","ballistic"]),
        ("world",[OUT/"ui/world_logic_check.exe"])]
    for name,args in commands:
        log=work/(name+".log")
        with log.open("wb") as stream:
            p=subprocess.run(list(map(str,args)),cwd=ROOT,env=env,stdout=stream,stderr=subprocess.STDOUT,timeout=600)
        records.append(dict(name=name,exit_code=p.returncode,log=str(log),sha256=hashlib.sha256(log.read_bytes()).hexdigest().upper()))
        (work/"software-checks.json").write_text(json.dumps(records,indent=2),encoding="utf-8")
        print(name,"PASS" if p.returncode==0 else "FAIL",flush=True)
        if p.returncode:
            print(log.read_text(encoding="utf-8",errors="replace")[-5000:]);return 1
    return 0
if __name__=="__main__":raise SystemExit(main())
