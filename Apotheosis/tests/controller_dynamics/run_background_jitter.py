"""Run a new isolated experiment without changing the release EXE or devices."""
from pathlib import Path
import hashlib
import json
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'Apotheosis/tests/latency_pipeline'))
from run_requested_features import environment

OUT = ROOT / 'build/local-release/pipeline-checks/background-jitter'
COMPILER = 'D:/Kaochuan/tool/msvc/VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64/cl.exe'


def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest().upper()


def main():
    OUT.mkdir(exist_ok=True)
    env = environment()
    src = ROOT / 'Apotheosis/src'
    files = [Path(__file__).with_name('reproduce_background_jitter.cpp')]
    files += [src / 'control' / name for name in ('types.cpp', 'anchor.cpp', 'recovered_pid.cpp',
                                               'recovered_tracker.cpp', 'recovered_aim_controller.cpp')]
    release = ROOT / 'Release/Apotheosis.exe'
    before = sha(release)
    with (OUT / 'build.log').open('wb') as log:
        objects = []
        for i, file in enumerate(files):
            obj = OUT / f'background-{i}.obj'
            command = [COMPILER, '/nologo', '/c', '/O2', '/std:c++20', '/EHsc', '/utf-8',
                       '/Zc:char8_t-', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN',
                       '/I' + str(src), str(file), '/Fo' + str(obj)]
            subprocess.run(command, cwd=OUT, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
            objects.append(obj)
        exe = OUT / 'background-jitter.exe'
        subprocess.run([COMPILER, '/nologo', *map(str, objects), '/Fe:' + str(exe)],
                       cwd=OUT, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    with (OUT / 'run.log').open('wb') as log:
        subprocess.run([str(exe), str(OUT)], cwd=OUT, env=env, stdout=log,
                       stderr=subprocess.STDOUT, check=True, timeout=180)
    assert sha(release) == before
    manifest = dict(release_sha256_before=before, release_sha256_after=sha(release),
                    sources=[dict(path=str(f), sha256=sha(f)) for f in files],
                    hardware_io=False, model_inference=False,
                    logs=[dict(path=str(OUT / n), sha256=sha(OUT / n)) for n in ('build.log', 'run.log', 'summary.csv')])
    (OUT / 'run-manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    print((OUT / 'run.log').read_text())


if __name__ == '__main__':
    main()
