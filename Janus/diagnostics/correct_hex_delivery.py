"""Restore the established zero-address Janus HEX delivery; never flash a device."""
import hashlib
import json
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT.parent / 'tool/janus-maintenance/build/firmware'

def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def read_hex(path):
    memory = {}
    upper = 0
    eof = False
    entry = None
    for line in path.read_text().splitlines():
        assert line.startswith(':') and not eof, path
        record = bytes.fromhex(line[1:])
        assert len(record) == record[0] + 5 and sum(record) % 256 == 0, path
        count, address, kind = record[0], int.from_bytes(record[1:3], 'big'), record[3]
        if kind == 0:
            for offset, value in enumerate(record[4:4+count]):
                at = upper + address + offset
                assert at not in memory, (path, at)
                memory[at] = value
        elif kind == 4:
            assert count == 2
            upper = int.from_bytes(record[4:6], 'big') << 16
        elif kind == 2:
            assert count == 2
            upper = int.from_bytes(record[4:6], 'big') << 4
        elif kind == 5:
            assert count == 4
            entry = int.from_bytes(record[4:8], 'big')
        elif kind == 1:
            assert count == 0
            eof = True
        else:
            raise AssertionError((path, 'unsupported HEX record', kind))
    assert eof and memory
    start, end = min(memory), max(memory)
    payload = bytes(memory.get(at, 0) for at in range(start, end+1))
    return {'start': start, 'end': end, 'entry': entry, 'bytes': len(payload)}, payload

def main():
    obj = BUILD / 'obj'
    manifest_path = BUILD / 'build-manifest.json'
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    binary = (obj / 'km002.bin').read_bytes()
    assert sha(obj/'km002.bin') == manifest['outputs']['km002.bin']
    previous = ROOT / 'Release/Janus-v1.21.hex'
    old_info, _ = read_hex(previous)
    source = obj / 'km002.hex'
    info, payload = read_hex(source)
    assert old_info['start'] == info['start'] == 0
    assert info['entry'] in (None, 0) and info['end'] < 0x7F000 and payload == binary
    assert sha(source) == manifest['outputs']['km002.hex']
    elf = (obj/'km002.elf').read_bytes()
    assert elf[:6] == b'\x7fELF\x01\x01' and int.from_bytes(elf[24:28], 'little') == 0
    target = obj / 'Janus1.22.hex'
    original_sha = sha(target) if target.exists() else None
    if target.exists():
        original_info, original_payload = read_hex(target)
        assert original_payload == binary, 'Target contains another program; do not overwrite it'
        if original_info['start'] != 0:
            assert original_info['start'] == 0x08000000
            assert original_sha == manifest['outputs']['km002_0x08000000.hex']
            backup = BUILD.parent/'rollback'/(original_sha+'.hex')
            if not backup.exists():
                shutil.copy2(target, backup)
            assert sha(backup) == original_sha
            manifest.setdefault('archived_outputs', {})['km002_0x08000000.hex'] = str(backup)
    else:
        original_info = None
    assert original_sha is None or sha(target) == original_sha
    shutil.copy2(source, target)
    corrected_info, corrected_payload = read_hex(target)
    assert corrected_info == info and corrected_payload == binary and target.read_bytes() == source.read_bytes()
    manifest.update(primary_hex='km002.hex', primary_flash_base=0, primary_hex_sha256=sha(source))
    manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding='utf-8')
    audit = dict(previous_release=str(previous), previous_sha256=sha(previous), previous_hex=old_info,
        corrected_delivery=str(target), corrected_sha256=sha(target), corrected_hex=corrected_info,
        replaced_sha256=original_sha, replaced_hex=original_info,
        payload_sha256=hashlib.sha256(binary).hexdigest(), payload_unchanged=True,
        elf_entry=0, device_flashed=False)
    (ROOT/'build/local-release/pipeline-checks/固件地址核对.json').write_text(
        json.dumps(audit, ensure_ascii=False, indent=2), encoding='utf-8')
    print(json.dumps(audit, ensure_ascii=False))

if __name__ == '__main__':
    main()
