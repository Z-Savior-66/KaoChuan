"""Check idempotent hotkey profile selection using the existing test cache."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_requested_features import ROOT, OUT, CMAKE, environment


def main():
    records = []
    env = environment()
    build = OUT / "ui"
    commands = [
        ("build", [CMAKE, "--build", build, "--target", "requested_features_check", "input_routing", "--parallel", "2"]),
        ("features", [build / "requested_features_check.exe"]),
        ("input-routing", [build / "input-routing/input_routing.exe"]),
    ]
    for name, args in commands:
        path = OUT / ("hotkey-select-" + name + ".log")
        with path.open("wb") as stream:
            result = subprocess.run([str(x) for x in args], cwd=ROOT, env=env,
                                    stdout=stream, stderr=subprocess.STDOUT, timeout=600)
        records.append(dict(name=name, exit_code=result.returncode, log=str(path),
                            sha256=hashlib.sha256(path.read_bytes()).hexdigest().upper()))
        (OUT / "hotkey-select-checks.json").write_text(json.dumps(records, indent=2), encoding="utf-8")
        print(name, "PASS" if not result.returncode else "FAIL", flush=True)
        if result.returncode:
            print(path.read_text(encoding="utf-8", errors="replace")[-4000:])
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
