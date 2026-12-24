"""Check expanded lead limits in the existing cache and preserve prior evidence."""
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
    commands = [
        ("build", [CMAKE, "--build", OUT / "ui", "--target", "pid_modes_ui_check", "--parallel", "2"]),
        ("pid-ui", [OUT / "ui/pid_modes_ui_check.exe"]),
        ("historical", [sys.executable, ROOT / "Apotheosis/tests/controller_dynamics/run_pid_isolation.py"]),
    ]
    legacy_logs = [OUT / name for name in ("pid-isolation-build.log", "pid-isolation.log", "pid-isolation-modes.log")]
    saved = {p: p.read_bytes() if p.exists() else None for p in legacy_logs}
    try:
        for name, args in commands:
            log = OUT / ("lead-limit-" + name + ".log")
            with log.open("wb") as stream:
                result = subprocess.run([str(a) for a in args], cwd=ROOT, env=env,
                                        stdout=stream, stderr=subprocess.STDOUT, timeout=600)
            records.append(dict(name=name, exit_code=result.returncode, log=str(log),
                                sha256=hashlib.sha256(log.read_bytes()).hexdigest().upper()))
            (OUT / "lead-limit-checks.json").write_text(json.dumps(records, indent=2), encoding="utf-8")
            print(name, "PASS" if not result.returncode else "FAIL", flush=True)
            if result.returncode:
                print(log.read_text(encoding="utf-8", errors="replace")[-4000:])
                return 1
    finally:
        for path, old in saved.items():
            if path.exists():
                (OUT / ("lead-limit-" + path.name)).write_bytes(path.read_bytes())
            if old is not None:
                path.write_bytes(old)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
