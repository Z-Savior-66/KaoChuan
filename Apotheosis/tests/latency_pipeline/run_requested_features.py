"""Run the 2026-11-07 feature checks in existing caches; never flash devices.

Stages: aim, janus, control, firmware. The Janus stage preserves CTest failures.
The application release is built separately using the root build-vmp.ps1 only.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[3]
OUT = ROOT / "build/local-release/pipeline-checks"
CMAKE = Path("D:/Kaochuan/tool/python/Lib/site-packages/cmake/data/bin/cmake.exe")
QT = Path("D:/Kaochuan/tool/qt/6.8.3/msvc2022_64")


def environment():
    raw = subprocess.check_output(
        'cmd /d /s /c "call D:\\Kaochuan\\tool\\msvc\\setup_x64.bat >nul && set"',
        text=True, encoding="utf-8", errors="replace")
    env = {key.upper(): value for key, value in os.environ.items()}
    for line in raw.splitlines():
        if "=" in line and not line.startswith("="):
            key, value = line.split("=", 1)
            env[key.upper()] = value
    env.update(QT_QPA_PLATFORM="offscreen", QT_PLUGIN_PATH=str(QT / "plugins"))
    env["PATH"] = str(ROOT / "Release") + ";" + env.get("PATH", "")
    return env


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", choices=["aim", "janus", "control", "firmware"], required=True)
    args = parser.parse_args()
    env = environment()
    records = []

    def run(name, command, timeout=600):
        path = OUT / (name + ".log")
        with path.open("wb") as stream:
            result = subprocess.run([str(x) for x in command], cwd=ROOT, env=env,
                                    stdout=stream, stderr=subprocess.STDOUT, timeout=timeout)
        records.append(dict(name=name, exit_code=result.returncode, log=str(path),
                            sha256=hashlib.sha256(path.read_bytes()).hexdigest().upper()))
        print(name, "PASS" if result.returncode == 0 else "FAIL", flush=True)
        return result.returncode == 0

    if args.stage == "aim":
        build = OUT / "ui"
        targets = ["requested_features_check", "pid_modes_ui_check", "response_ui_check",
                   "response_dispatch_check", "response_flash_check", "response_protocol_check",
                   "independent_response_check", "janus_watchdog_check", "input_routing", "net_keyboard_check"]
        if run("requested-aim-build", [CMAKE, "--build", build, "--target", *targets, "--parallel", "2"]):
            for target in targets:
                exe = (build / "input-routing" if target == "input_routing" else build) / (target + ".exe")
                command = [exe]
                if target == "pid_modes_ui_check":
                    command.append(OUT / "requested-pid-ui.png")
                elif target == "response_ui_check":
                    command.append(OUT / "requested-dual-janus-ui.png")
                elif target == "janus_watchdog_check":
                    command.append(OUT / "requested-reconnect-fixture.log")
                run(target, command, 90)
    elif args.stage == "janus":
        native = ROOT / "build/janus-v120-native"
        configured = run("janus-native-configure", [CMAKE, "-S", ROOT / "Janus", "-B", native,
                                                    "-DCMAKE_PREFIX_PATH=" + str(QT)])
        if configured and run("janus-native-build", [CMAKE, "--build", native, "--parallel", "2"]):
            run("janus-native-test", [CMAKE.with_name("ctest.exe"), "--test-dir", native, "--output-on-failure"])
        ui = ROOT / "build/local-release/janus-fast-check/control"
        if run("janus-ui-build", [CMAKE, "--build", ui, "--parallel", "2"]):
            run("janus-ui-test", [CMAKE.with_name("ctest.exe"), "--test-dir", ui, "--output-on-failure"])
            run("requested-mapping-render", [ui / "janus_mapping_ui.exe", OUT / "requested-mapping"])
    elif args.stage == "control":
        run("requested-control-regression", [sys.executable, ROOT / "Apotheosis/tests/latency_pipeline/run.py", "--control-regression"])
        run("requested-pid-isolation", [sys.executable, ROOT / "Apotheosis/tests/controller_dynamics/run_pid_isolation.py"])
    else:
        run("requested-firmware-build", [sys.executable, ROOT / "Janus/firmware/tools/build_firmware.py",
                                        "--evt", "D:/Kaochuan/tool/janus-maintenance/wch-evt-minimal/EVT/EXAM",
                                        "--toolchain", "D:/Kaochuan/tool/janus-maintenance/wch-gcc15"])
    index = OUT / "requested-checks-results.json"
    previous = json.loads(index.read_text(encoding="utf-8")) if index.exists() else {}
    previous[args.stage] = records
    index.write_text(json.dumps(previous, ensure_ascii=False, indent=2), encoding="utf-8")
    return int(any(record["exit_code"] for record in records))


if __name__ == "__main__":
    sys.exit(main())
