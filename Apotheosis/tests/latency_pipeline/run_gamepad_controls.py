"""Validate triple X sources and forced normal/swapped layouts; never flash hardware."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_requested_features import ROOT, OUT, CMAKE, QT, environment


def main():
    env = environment()
    records = []

    def run(name, args, expected_failure=False):
        path = OUT / ("gamepad-controls-" + name + ".log")
        with path.open("wb") as stream:
            result = subprocess.run([str(x) for x in args], cwd=ROOT, env=env,
                                    stdout=stream, stderr=subprocess.STDOUT, timeout=600)
        records.append(dict(name=name, exit_code=result.returncode, log=str(path),
                            sha256=hashlib.sha256(path.read_bytes()).hexdigest().upper()))
        (OUT / "gamepad-controls-checks.json").write_text(json.dumps(records, indent=2), encoding="utf-8")
        body = path.read_text(encoding="utf-8", errors="replace")
        baseline = expected_failure and result.returncode == 8 and "1 tests failed out of 37" in body and "test_net_bridge.cpp, line 52" in body
        print(name, "BASELINE_FAILURE" if baseline else "PASS" if not result.returncode else "FAIL", flush=True)
        if result.returncode and not baseline:
            print(body[-5000:], flush=True)
        return not result.returncode or baseline

    ui = OUT / "ui"
    if not run("configure", [CMAKE, "-S", ROOT / "Apotheosis/tests/latency_pipeline", "-B", ui]):
        return 1
    targets = ["gamepad_controls_check", "layout_delay_check", "response_dispatch_check", "response_flash_check",
               "response_protocol_check", "response_ui_check", "independent_response_check"]
    if not run("build", [CMAKE, "--build", ui, "--target", *targets, "--parallel", "2"]):
        return 1
    for name in targets:
        args = [ui / (name + ".exe")]
        if name == "response_ui_check":
            args.append(OUT / "gamepad-controls-ui.png")
        if not run(name, args):
            return 1
    control = ROOT / "build/local-release/janus-fast-check/control"
    if not run("control-build", [CMAKE, "--build", control, "--parallel", "2"]):
        return 1
    if not run("control-test", [CMAKE.with_name("ctest.exe"), "--test-dir", control, "--output-on-failure"]):
        return 1
    if not run("mapping-render", [control / "janus_mapping_ui.exe", OUT / "gamepad-controls-mapping"]):
        return 1
    native = ROOT / "build/janus-v120-native"
    if not run("native-configure", [CMAKE, "-S", ROOT / "Janus", "-B", native, "-DCMAKE_PREFIX_PATH=" + str(QT)]):
        return 1
    if not run("native-build", [CMAKE, "--build", native, "--parallel", "2"]):
        return 1
    if not run("native-test", [CMAKE.with_name("ctest.exe"), "--test-dir", native, "--output-on-failure"], True):
        return 1
    return int(not run("firmware-build", [sys.executable, ROOT / "Janus/firmware/tools/build_firmware.py",
                                         "--evt", "D:/Kaochuan/tool/janus-maintenance/wch-evt-minimal/EVT/EXAM",
                                         "--toolchain", "D:/Kaochuan/tool/janus-maintenance/wch-gcc15"]))


if __name__ == "__main__":
    raise SystemExit(main())
