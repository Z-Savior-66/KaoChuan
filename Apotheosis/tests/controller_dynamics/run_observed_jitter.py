"""Build and run the offline experiment inside the existing release build cache."""
from pathlib import Path
import os
import subprocess

root = Path(__file__).resolve().parents[3]
source = root / 'Apotheosis/src'
out = root / 'build/local-release/pipeline-checks'
scratch = out / 'observed-jitter-objects'
scratch.mkdir(exist_ok=True)
setup = scratch / 'environment.cmd'
setup.write_text('@call "D:\\Kaochuan\\tool\\msvc\\setup_x64.bat" >nul\n@set\n', encoding='ascii')
env = os.environ.copy()
p = subprocess.run([env['COMSPEC'], '/d', '/c', str(setup)], capture_output=True, text=True, check=True)
for line in p.stdout.splitlines():
    key, sep, value = line.partition('=')
    if sep and key.upper() in ('PATH', 'INCLUDE', 'LIB'):
        env[key.upper()] = value
refs = out / 'pid-references'
assert (refs/'observed_reference/recovered_aim_controller.cpp').is_file()
compiler = r'D:\Kaochuan\tool\msvc\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe'
sources = [Path(__file__).with_name('reproduce_observed_jitter.cpp')]
for folder in [source/'control', refs/'observed_reference']:
    sources += [folder/name for name in ['types.cpp','anchor.cpp','recovered_pid.cpp','recovered_tracker.cpp','recovered_aim_controller.cpp']]
with (out/'observed-jitter-build.log').open('w', encoding='utf-8') as log:
    objects = []
    for index, file in enumerate(sources):
        obj = scratch / f'{index}.obj'
        command = [compiler, '/nologo','/c','/O2','/std:c++20','/EHsc','/utf-8','/Zc:char8_t-',
                   '/DNOMINMAX','/DWIN32_LEAN_AND_MEAN','/I'+str(source),'/I'+str(refs),str(file),'/Fo'+str(obj)]
        p = subprocess.run(command, env=env, cwd=scratch, capture_output=True, text=True, errors='replace')
        log.write(p.stdout+p.stderr);log.flush()
        if p.returncode:
            raise RuntimeError(p.stdout+p.stderr)
        objects.append(str(obj))
    exe = scratch/'observed-jitter.exe'
    p = subprocess.run([compiler,'/nologo',*objects,'/Fe:'+str(exe)],env=env,cwd=scratch,capture_output=True,text=True,errors='replace')
    log.write(p.stdout+p.stderr)
    if p.returncode:
        raise RuntimeError(p.stdout+p.stderr)
p = subprocess.run([str(exe),str(out)],capture_output=True,text=True,check=True)
(out/'observed-jitter.log').write_text(p.stdout,encoding='utf-8')
print(p.stdout)
# Only remove this experiment's explicitly named helper files, not build caches.
for artifact in [setup, exe, *map(Path, objects)]:
    resolved = artifact.resolve()
    assert resolved.parent == scratch.resolve()
    resolved.unlink(missing_ok=True)
scratch.rmdir()
