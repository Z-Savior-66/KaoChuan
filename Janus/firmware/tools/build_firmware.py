"""Build a complete CH32V407 image using official WCH GCC15 and EVT sources.

Example: python build_firmware.py --evt D:/Kaochuan/tool/janus-maintenance/wch-evt-minimal/EVT/EXAM --toolchain D:/Kaochuan/tool/janus-maintenance/wch-gcc15
No device access or flashing. Outputs ELF/map/bin, zero-address and flash-alias HEX.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--evt', type=Path, required=True)
    parser.add_argument('--toolchain', type=Path, required=True)
    parser.add_argument('--output', type=Path, default=Path('D:/Kaochuan/tool/janus-maintenance/build/firmware'))
    args = parser.parse_args()
    firmware = Path(__file__).resolve().parents[1]
    evt, tool, out = args.evt.resolve(), args.toolchain.resolve(), args.output.resolve()
    for name in ('User', 'usb', 'eth', 'obj', 'temp', 'Ld'):
        (out/name).mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TEMP=str(out/'temp'), TMP=str(out/'temp'))
    suffix = '.exe' if os.name == 'nt' else ''
    gcc = tool/'bin'/('riscv32-wch-elf-gcc'+suffix)
    version = subprocess.check_output([str(gcc), '--version'], env=env, text=True).splitlines()[0]
    if '15.' not in version or 'wch' not in version:
        raise RuntimeError('Use the WCH GCC15 compiler; generic GCC does not support WCH fast interrupts')
    for p in (firmware/'User').iterdir():
        if p.suffix in ('.c', '.h'):
            shutil.copy2(p, out/'User'/p.name)
    system = evt/'USBHS/Device/CompositeKM/User'
    for name in ('system_ch32v4x7.c', 'system_ch32v4x7.h'):
        shutil.copy2(system/name, out/'User'/name)
    subprocess.run([sys.executable, str(firmware/'tools/prepare_clone_vendor.py'), str(evt), str(out/'usb')], check=True, env=env)
    for p in (evt/'ETH/NetLib').iterdir():
        if p.suffix in ('.c', '.h', '.a'):
            shutil.copy2(p, out/'eth'/p.name)
    linker = (evt/'SRC/Ld/Link.ld').read_text()
    assert '__stack_size = 2048;' in linker
    linker = linker.replace('__stack_size = 2048;', '__stack_size = 8192;')
    (out/'Ld/Link.ld').write_text(linker)
    include = [out/'User', out, out/'eth', evt/'SRC/Peripheral/inc', evt/'SRC/Core', evt/'SRC/Debug']
    arch = ['-march=rv32imac_zicsr_zifencei', '-mabi=ilp32', '-msmall-data-limit=8', '-msave-restore']
    flags = arch + ['-Os', '-g', '-std=gnu11', '-ffunction-sections', '-fdata-sections', '-fno-common', '-fsigned-char',
                    '-fstack-usage', '-Wall', '-Werror=implicit-function-declaration', '-Wno-unused-parameter']
    flags += ['-I'+str(p) for p in include]
    sources = sorted((out/'User').glob('*.c')) + sorted((out/'usb').glob('*.c'))
    sources += [out/'eth/eth_driver.c', evt/'SRC/Core/core_riscv.c', evt/'SRC/Debug/debug.c']
    sources += sorted((evt/'SRC/Peripheral/src').glob('*.c'))
    sources += [evt/'SRC/Startup/startup_ch32v4x7.S']
    objects = [out/'obj'/f'{i:03d}-{p.stem}.o' for i, p in enumerate(sources)]
    def compile_one(pair):
        source, obj = pair
        result = subprocess.run([str(gcc), *flags, '-c', str(source), '-o', str(obj)], capture_output=True, text=True, env=env)
        if result.stdout or result.stderr:
            print(result.stdout+result.stderr, end='')
        if result.returncode:
            raise RuntimeError('Compile failed: '+str(source))
    print(version, flush=True)
    with ThreadPoolExecutor(max_workers=4) as pool:
        list(pool.map(compile_one, zip(sources, objects)))
    elf = out/'obj/km002.elf'
    subprocess.run([str(gcc), *arch, '-nostartfiles', '-specs=nano.specs', '-specs=nosys.specs',
                    '-T'+str(out/'Ld/Link.ld'), '-Wl,--gc-sections,--print-memory-usage', '-Wl,-Map='+str(out/'obj/km002.map'),
                    *map(str, objects), '-Wl,--start-group', str(out/'eth/libwchnet.a'), '-lc', '-lm', '-Wl,--end-group', '-o', str(elf)], check=True, env=env)
    objcopy = tool/'bin'/('riscv32-wch-elf-objcopy'+suffix)
    for name, fmt, extra in (('km002.bin', 'binary', []), ('km002.hex', 'ihex', []),
                              ('km002_0x08000000.hex', 'ihex', ['--change-addresses=0x08000000'])):
        subprocess.run([str(objcopy), '-O', fmt, *extra, str(elf), str(out/'obj'/name)], check=True, env=env)
    subprocess.run([sys.executable, str(firmware/'tools/check_irq_vectors.py'), str(elf)], check=True, env=env)
    def sha(p):
        return hashlib.sha256(p.read_bytes()).hexdigest()
    # Existing Janus releases use the zero-address image. The 0x08000000
    # variant is an address-alias intermediate, not the default delivery.
    manifest = dict(compiler=version, stack_reserved_bytes=8192,
                    primary_hex='km002.hex', primary_flash_base=0,
                    primary_hex_sha256=sha(out/'obj/km002.hex'),
                    inputs={str(p): sha(p) for p in sources},
                    outputs={p.name: sha(p) for p in (out/'obj').iterdir() if p.suffix in ('.elf', '.bin', '.hex', '.map')},
                    hardware_validation='not flashed or tested on physical peripherals')
    (out/'build-manifest.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    print('Full firmware image and interrupt-vector checks complete:', out/'obj', flush=True)


if __name__ == '__main__':
    main()
