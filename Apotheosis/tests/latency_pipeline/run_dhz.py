"""Loopback DHZ checks in the existing cache; no physical box commands."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_requested_features import ROOT, OUT, CMAKE, environment

BASELINE_REF = '8e28a9f335deed316185883c55149f94208f22d5'

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', action='store_true')
    args = parser.parse_args()
    env = environment()
    build = OUT / 'ui'
    source = ROOT / 'Apotheosis/src/mouse'
    if args.baseline:
        source = OUT / 'dhz-baseline'
        source.mkdir(exist_ok=True)
        # These two files were unchanged at task start; preserve original code.
        for name in ('dhzbox_driver.h', 'dhzbox_driver.cpp'):
            raw = subprocess.check_output(['git', 'show', BASELINE_REF + ':Apotheosis/src/mouse/' + name], cwd=ROOT)
            (source / name).write_bytes(raw)
    prefix = 'dhz-baseline' if args.baseline else 'dhz-fixed'
    records = []
    def run(name, command):
        path = OUT / (name + '.log')
        with path.open('wb') as stream:
            result = subprocess.run([str(x) for x in command], cwd=ROOT, env=env,
                                    stdout=stream, stderr=subprocess.STDOUT, timeout=300)
        records.append(dict(name=name, exit_code=result.returncode, log=str(path),
                            sha256=hashlib.sha256(path.read_bytes()).hexdigest().upper()))
        print(name, result.returncode, flush=True)
        if result.returncode:
            print(path.read_text(encoding='utf-8', errors='replace')[-5000:])
        return result.returncode == 0
    ok = run(prefix + '-configure', [CMAKE, '-S', ROOT / 'Apotheosis/tests/latency_pipeline', '-B', build,
              '-DDHZ_DRIVER_SOURCE_DIR=' + str(source), '-DDHZ_LEGACY_BASELINE=' + ('ON' if args.baseline else 'OFF')])
    if ok:
        ok = run(prefix + '-build', [CMAKE, '--build', build, '--target', 'dhz_recovery_check', 'input_routing', '--parallel', '2'])
    if ok:
        ok = run(prefix + '-test', [build / 'dhz_recovery_check.exe'])
    if ok and not args.baseline:
        ok = run('dhz-input-routing', [build / 'input-routing/input_routing.exe'])
    (OUT / (prefix + '-results.json')).write_text(json.dumps(dict(records=records, baseline_ref=BASELINE_REF,
        test_sha256=hashlib.sha256((Path(__file__).with_name('test_dhz.cpp')).read_bytes()).hexdigest().upper(), sources=[
        dict(path=str(source / n), sha256=hashlib.sha256((source / n).read_bytes()).hexdigest().upper())
        for n in ('dhzbox_driver.h', 'dhzbox_driver.cpp')]), ensure_ascii=False, indent=2), encoding='utf-8')
    return int(not ok)


if __name__ == '__main__':
    raise SystemExit(main())
