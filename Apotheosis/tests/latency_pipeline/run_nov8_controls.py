"""Focused hotkey/class/capture/layout checks using retained caches; no devices."""
import json
import hashlib
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_requested_features import ROOT, OUT, CMAKE, environment


def main():
    env = environment()
    records = []

    def run(name, args, timeout=600):
        path = OUT / ("nov8-" + name + ".log")
        with path.open("wb") as stream:
            result = subprocess.run([str(x) for x in args], cwd=ROOT, env=env,
                                    stdout=stream, stderr=subprocess.STDOUT, timeout=timeout)
        records.append(dict(name=name, exit_code=result.returncode, log=str(path),
                            sha256=hashlib.sha256(path.read_bytes()).hexdigest().upper()))
        (OUT / "nov8-checks.json").write_text(json.dumps(records, indent=2), encoding="utf-8")
        print(name, "PASS" if not result.returncode else "FAIL", flush=True)
        if result.returncode:
            print(path.read_text(encoding="utf-8", errors="replace")[-4000:], flush=True)
        return not result.returncode

    ui = OUT / "ui"
    targets = ["requested_features_check", "layout_delay_check", "response_dispatch_check",
               "response_flash_check", "response_protocol_check", "response_ui_check",
               "independent_response_check", "dhz_recovery_check", "input_routing"]
    if not run("configure", [CMAKE, "-S", ROOT / "Apotheosis/tests/latency_pipeline", "-B", ui,
                              "-DDHZ_LEGACY_BASELINE=OFF", "-DDHZ_DRIVER_SOURCE_DIR=" + str(ROOT / "Apotheosis/src/mouse")]):
        return 1
    if not run("build", [CMAKE, "--build", ui, "--target", *targets, "--parallel", "2"]):
        return 1
    for target in targets:
        exe = ui / ("input-routing/input_routing.exe" if target == "input_routing" else target + ".exe")
        if not run(target, [exe]):
            return 1
    world = ROOT / "build/local-world-tests"
    if not run("world-configure", [CMAKE, "-S", ROOT / "Apotheosis/tests/world_model_tests", "-B", world, "-DTC=D:/Kaochuan/tool"]):
        return 1
    if not run("world-build", [CMAKE, "--build", world, "--target", "world_ui", "world_logic", "capture_regression", "--parallel", "2"]):
        return 1
    for target in ("world_ui", "world_logic", "capture_regression"):
        args = [world / (target + ".exe")]
        if target == "world_ui":
            args.extend([ROOT / "Release", OUT])
        if not run(target, args):
            return 1
    control = ROOT / "build/local-release/janus-fast-check/control"
    if not run("janus-build", [CMAKE, "--build", control, "--parallel", "2"]):
        return 1
    if not run("janus-test", [CMAKE.with_name("ctest.exe"), "--test-dir", control, "--output-on-failure"]):
        return 1
    if not run("control-regression", [sys.executable, ROOT / "Apotheosis/tests/latency_pipeline/run.py", "--control-regression"]):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
