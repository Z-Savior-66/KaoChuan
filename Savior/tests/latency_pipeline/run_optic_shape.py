"""Reuse existing caches and keep every attempt's logs under the model evidence."""
from pathlib import Path
import sys,subprocess,json,argparse
sys.path.insert(0,str(Path(__file__).resolve().parent))
from run_requested_features import ROOT,OUT,CMAKE,environment
WORK=OUT/'nov19-optic-model';BUILD=OUT/'ui'
def main():
    parser=argparse.ArgumentParser();parser.add_argument('--name',required=True);parser.add_argument('--targets',nargs='*',default=['optic_shape_check','nov15_features_check','nov15_widgets_compile','prediction_history_check']);parser.add_argument('--run',nargs='*',default=['optic_shape_check','nov15_features_check','prediction_history_check']);a=parser.parse_args();records=[];env=environment()
    def run(name,command):
        path=WORK/(a.name+'-'+name+'.log');assert not path.exists(),path
        with path.open('wb') as stream:r=subprocess.run([str(x) for x in command],cwd=ROOT,env=env,stdout=stream,stderr=subprocess.STDOUT)
        records.append(dict(name=name,exit_code=r.returncode,log=str(path)));(WORK/(a.name+'-checks.json')).write_text(json.dumps(records,indent=2),encoding='utf-8');print(name,r.returncode,flush=True)
        if r.returncode:raise SystemExit(r.returncode)
    if a.targets:run('build',[CMAKE,'--build',BUILD,'--target',*a.targets,'--parallel','2'])
    for target in a.run:run(target,[BUILD/(target+'.exe'),WORK/'model-fixtures.json',WORK/(a.name+'-cpp-model.json')] if target=='optic_shape_check' else [BUILD/(target+'.exe')])
if __name__=='__main__':main()
