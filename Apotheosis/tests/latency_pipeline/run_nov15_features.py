"""Feature validation in the retained UI cache, with explicit persisted logs."""
import argparse,json,subprocess,sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import CMAKE,environment,ROOT
OUT=ROOT/'build/local-release/pipeline-checks/nov15-features'
BUILD=ROOT/'build/local-release/pipeline-checks/ui'
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--name',required=True)
    parser.add_argument('--targets',nargs='*',default=['nov15_features_check','nov15_widgets_compile','optic_probe','prediction_history_check'])
    parser.add_argument('--run',nargs='*',default=['nov15_features_check','prediction_history_check'])
    parser.add_argument('--optic',action='store_true')
    args=parser.parse_args();env=environment();records=[]
    def run(name,command):
        log=OUT/(args.name+'-'+name+'.log')
        if log.exists():raise RuntimeError('Preserve prior log: '+str(log))
        with log.open('wb') as stream:r=subprocess.run([str(x) for x in command],cwd=ROOT,env=env,stdout=stream,stderr=subprocess.STDOUT)
        records.append(dict(name=name,exit_code=r.returncode,log=str(log)))
        print(name,r.returncode,flush=True)
        (OUT/(args.name+'-checks.json')).write_text(json.dumps(records,indent=2),encoding='utf-8')
        if r.returncode:raise SystemExit(r.returncode)
    if args.targets:run('build',[CMAKE,'--build',BUILD,'--target',*args.targets,'--parallel','2'])
    for exe in args.run:run(exe,[BUILD/(exe+'.exe')])
    if args.optic:run('optic',[BUILD/'optic_probe.exe',OUT/'optic-references',OUT/(args.name+'-optic.csv')])
if __name__=='__main__':main()
