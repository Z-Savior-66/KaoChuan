"""Validate the 1.20/API7 firmware and deliver only HEX/notes to the existing Release directory.

Uses the existing build cache, never flashes hardware and never creates a ZIP.
"""
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
FIRMWARE = ROOT/'Janus/firmware'
sys.path.insert(0, str(FIRMWARE/'tools'))
from check_irq_vectors import check
from release_injection_latency import validate_hex


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    build = Path('D:/Kaochuan/tool/janus-maintenance/build/firmware')
    obj = build/'obj'
    release = ROOT/'Release'
    assert release.is_dir(), 'Use the existing release directory'
    config = (FIRMWARE/'User/app_cfg.h').read_text(encoding='utf-8')
    assert re.search(r'FW_VERSION\s+0x0120u', config)
    assert re.search(r'FW_API_VERSION\s+7u', config)
    sources = {}
    for source in (FIRMWARE/'User').iterdir():
        if source.suffix in ('.c', '.h'):
            assert source.read_bytes() == (build/'User'/source.name).read_bytes(), source
            sources[str(source.relative_to(ROOT))] = sha(source)
    assert not check(obj/'km002.elf')
    nm = Path('D:/Kaochuan/tool/janus-maintenance/wch-gcc15/bin/riscv32-wch-elf-nm.exe')
    symbols = subprocess.check_output([str(nm), str(obj/'km002.elf')], text=True)
    assert not re.search(r'\b(?:host_split_|usb_split_)\w+', symbols), 'Withdrawn SPLIT code linked into the firmware'
    assert 'gp_map' in symbols and 'gp_valid' in symbols and 'gp_descriptors' in symbols
    assert 'host_hid_poll_period_us' in symbols and 'host_hid_keyboard_payload_valid' in symbols
    vendor = (build/'usb/ch32v407_usbhs_host.c').read_text(encoding='utf-8')
    assert 'host_split_' not in vendor and 'usb_split_' not in vendor
    binary = (obj/'km002.bin').read_bytes()
    validate_hex(obj/'km002.hex', binary, 0)
    validate_hex(obj/'km002_0x08000000.hex', binary, 0x08000000)
    assert b'1.20-r4 mixed mouse output' in binary
    host_config=(build/'usb/usb_host_config.h').read_text(encoding='utf-8')
    limits=(FIRMWARE/'User/host_limits.h').read_text(encoding='utf-8')
    assert '#define JANUS_HOST_MAX_INTERFACES 6u' in limits
    assert '#define DEF_INTERFACE_NUM_MAX JANUS_HOST_MAX_INTERFACES' in host_config
    native = (ROOT/'build/local-release/janus-native-tests.txt').read_text(encoding='utf-8-sig')
    assert '100% tests passed, 0 tests failed out of 35' in native
    repro=(ROOT/'build/local-release/janus-rog-output-before.txt').read_text(encoding='utf-8-sig')
    repaired=(ROOT/'build/local-release/janus-rog-output-after.txt').read_text(encoding='utf-8-sig')
    assert 'failures=10' in repro and 'failures=0' in repaired
    checks=(ROOT/'build/local-release/janus-six-interface-checks.txt').read_text(encoding='utf-8-sig')
    for marker in ('actual 0B05:1ACE five-interface configuration', 'sixth-interface keyboard/diagnostics',
                   'all six FS interfaces', 'sixth-interface diagnostics/queue', 'fifth ROG interface maps'):
        assert marker in checks, marker
    output = (ROOT/'build/local-release/janus-fast-check.txt').read_text(encoding='utf-8-sig')
    assert '23 checks, 0 failures' in output
    cross = (ROOT/'build/local-release/janus-firmware-build.txt').read_text(encoding='utf-8-sig')
    assert 'error:' not in cross and 'Full firmware image' in cross
    ram = int(re.search(r'RAM:\s+(\d+) B', cross)[1])
    assert ram <= 135*1024
    assert 135*1024-ram>=2048, 'Leave at least 2KiB beyond the separately reserved 8KiB stack'
    target = release/'Janus-v1.20.hex'
    # Preserve the previous delivery in the maintenance cache, not another runtime.
    rollback=build.parent/'rollback';rollback.mkdir(exist_ok=True)
    if target.exists() and sha(target)!=sha(obj/'km002.hex'):
        old_sha=sha(target);backup=rollback/(old_sha+'.hex')
        if not backup.exists():shutil.copy2(target,backup)
    shutil.copy2(obj/'km002.hex', target)
    assert target.read_bytes() == (obj/'km002.hex').read_bytes()
    guide = (ROOT/'Janus/gamepads/使用说明.txt').read_text(encoding='utf-8')
    notes = release/'Janus-v1.20-说明.txt'
    notes.write_text(guide, encoding='utf-8-sig')
    report = dict(version='1.20', api=7, revision='1.20-r4-mixed-mouse-output',
        flash_bytes=len(binary), ram_bytes=ram, stack_reserved_bytes=8192,
        unallocated_ram_bytes=135*1024-ram, max_interfaces_per_device=6,
        rog_compatibility=dict(vid='0B05',pid='1ACE',captured_interfaces=[0,1,2,3,5],
            config_replay='passed', synthetic_sixth_interface_and_input='passed', physical_validation=False),
        old_recorder_interface_display_limit=4,
        native_suites=35, early_output_checks=23, irq_vectors=15,
        mixed_source_output=dict(captured_mouse_reports=15845, decoded_report_bytes=11,
            source_selection_replay='dedicated mouse preferred to embedded keyboard mouse',
            physical_merge_replay='movement/button/wheel trigger output while clone receiver is idle',
            failed_checks_before=10,failed_checks_after=0,physical_validation=False),
        gamepad=dict(mode=2, profiles=136, selectable_xusb_templates=57, catalog_signature='824516FB', original_usb_capture=False, minimum_20_per_major_brand_met=False),
        kmnet=dict(automatic_serial_discovery=True, baud_switch=False, wire_protocol='KMBOX NET unencrypted UDP', live_client_test='real kmNet client with simulated serial board'),
        split_linked=False, mouse_quirk='046D:C54D FS primary interrupt mouse: 1000us; raw bInterval unchanged',
        hardware_validation='not flashed or tested on physical peripherals',
        files={target.name: sha(target), notes.name: sha(notes)}, firmware_sources=sources,
        build_manifest_sha256=sha(build/'build-manifest.json'))
    (release/'Janus-v1.20.validation.json').write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps(dict(firmware=str(target), revision=report['revision'], sha256=sha(target),
                         flash_bytes=len(binary), ram_bytes=ram, split_linked=False), ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
