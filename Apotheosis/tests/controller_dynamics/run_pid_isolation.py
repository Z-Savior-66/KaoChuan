"""Targeted checks in the retained release cache; never builds the application."""
from pathlib import Path
import os
import subprocess
import json
import hashlib

root=Path(__file__).resolve().parents[3]
src=root/'Apotheosis/src'
out=root/'build/local-release/pipeline-checks'
if not (out/'pid-references/observed_reference/recovered_aim_controller.h').exists():
    import sys
    subprocess.run([sys.executable,str(Path(__file__).with_name('prepare_pid_references.py')),str(out/'pid-references')],cwd=root,check=True)
baseline=out/'isolation-reference'
if not (baseline/'snapshot.json').exists():
    baseline.mkdir(exist_ok=True)
    commit='8e28a9f335deed316185883c55149f94208f22d5'
    names=subprocess.check_output(['git','ls-tree','--name-only',f'{commit}:Apotheosis/src/control'],cwd=root).decode().splitlines()
    snapshot={}
    for name in names:
        if not name.endswith(('.h','.cpp')):continue
        raw=subprocess.check_output(['git','show',f'{commit}:Apotheosis/src/control/{name}'],cwd=root)
        snapshot[name]=hashlib.sha256(raw).hexdigest()
        body=raw.decode('utf-8').replace('namespace control','namespace isolation_reference').replace('control::','isolation_reference::')
        (baseline/name).write_text(body,encoding='utf-8')
    (baseline/'snapshot.json').write_text(json.dumps(snapshot,indent=2),encoding='utf-8')
temp=out/'pid-isolation-objects'
temp.mkdir(exist_ok=True)
setup=temp/'environment.cmd'
setup.write_text('@call "D:\\Kaochuan\\tool\\msvc\\setup_x64.bat" >nul\n@set\n',encoding='ascii')
env=os.environ.copy()
p=subprocess.run([env['COMSPEC'],'/d','/c',str(setup)],capture_output=True,text=True,check=True)
for line in p.stdout.splitlines():
    key,sep,value=line.partition('=')
    if sep and key.upper() in ('PATH','INCLUDE','LIB'):env[key.upper()]=value
cl=r'D:\Kaochuan\tool\msvc\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe'
core=['types.cpp','anchor.cpp','recovered_pid.cpp','recovered_tracker.cpp','recovered_aim_controller.cpp']
common=[src/'control'/f for f in core]
cases={
 'pid-isolation': [Path(__file__).with_name('test_pid_isolation.cpp')]+common+[out/'isolation-reference'/f for f in core],
 'pid-isolation-modes':[Path(__file__).with_name('test_pid_modes.cpp')]+common+
     [out/'pid-references/classic_reference/recovered_pid.cpp']+[out/'pid-references/observed_reference'/f for f in core],
}
objects={};created=[setup]
with (out/'pid-isolation-build.log').open('w',encoding='utf-8') as log:
    for name,sources in cases.items():
        target=[]
        for file in sources:
            key=str(file)
            if key not in objects:
                obj=temp/f'{len(objects)}.obj'
                command=[cl,'/nologo','/c','/O2','/std:c++20','/EHsc','/utf-8','/Zc:char8_t-',
                    '/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/I'+str(src),'/I'+str(out),'/I'+str(out/'pid-references'),
                    str(file),'/Fo'+str(obj)]
                p=subprocess.run(command,cwd=temp,env=env,capture_output=True,text=True,errors='replace')
                log.write(p.stdout+p.stderr);log.flush()
                if p.returncode:raise RuntimeError(p.stdout+p.stderr)
                objects[key]=obj;created.append(obj)
            target.append(str(objects[key]))
        exe=temp/f'{name}.exe';created.append(exe)
        p=subprocess.run([cl,'/nologo',*target,'/Fe:'+str(exe)],cwd=temp,env=env,capture_output=True,text=True,errors='replace')
        log.write(p.stdout+p.stderr);log.flush()
        if p.returncode:raise RuntimeError(p.stdout+p.stderr)
        p=subprocess.run([str(exe)],capture_output=True,text=True,errors='replace')
        (out/f'{name}.log').write_text(p.stdout+p.stderr,encoding='utf-8')
        print(p.stdout+p.stderr,flush=True)
        if p.returncode:raise RuntimeError(f'{name} failed: {p.returncode}')
for f in created:
    assert f.resolve().parent==temp.resolve()
    f.unlink(missing_ok=True)
temp.rmdir()
