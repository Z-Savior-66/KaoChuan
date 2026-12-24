"""Bounded production capture checks. Desktop activity is not a game benchmark."""
import json
from pathlib import Path
import subprocess
from analyze_diagnostics import analyze

ROOT = Path(__file__).resolve().parents[2]
EXE = ROOT / 'build/NDI发射端/ndi_sender.exe'
DESTINATION = ROOT / 'NDI/analysis/ndi-direct-fix-20261013'


def test(label, arguments):
    previous = set(EXE.parent.joinpath('logs').glob('*/session.json'))
    process = subprocess.run([str(EXE), '--capture-only', '--seconds', '4', *arguments],
                             capture_output=True, timeout=20,
                             creationflags=subprocess.CREATE_NO_WINDOW)
    assert process.returncode == 0, process.stdout.decode(errors='replace')
    sessions = set(EXE.parent.joinpath('logs').glob('*/session.json')) - previous
    assert len(sessions) == 1
    folder = sessions.pop().parent
    result = analyze(folder, 1)
    summary, counts = result['writer_summary'], result['counts_all']
    assert summary['clean_stop'] and not summary['io_failed']
    assert not summary['trace_dropped'] and not summary['field_overflow'] and not summary['live_write_errors']
    assert not result['trace_json_errors'] and not result['duplicate_publish_ids']
    # A static desktop may update at 30 Hz or less; frame-rate thresholds are
    # inappropriate here. The concurrent synthetic fixture supplies 192 frames.
    assert counts.get('acquire', 0) > 10 and counts.get('readback', 0) > 10
    assert not counts.get('capture_reset') and not counts.get('acquire_error')
    assert counts['acquire'] == counts['readback'] + counts.get('drop_readback', 0) + counts.get('discard_staging', 0)
    assert counts['readback'] == counts['publish']
    setups = []
    direct = '--split-capture' not in arguments and '--legacy-capture' not in arguments
    for line in (folder / 'events.jsonl').read_text(encoding='utf-8').splitlines():
        event = json.loads(line)
        if event['event'] == 'capture_setup':
            setups.append(event)
    assert len(setups) == 1 and bool(setups[0]['direct_readback']) == direct
    assert bool(setups[0]['split_devices']) == ('--split-capture' in arguments)
    assert result['config']['capture_pipeline'] == ('direct_staging' if direct else
        'independent_devices' if '--split-capture' in arguments else 'shared_context')
    if direct:
        assert not counts.get('roi_handoff') and not counts.get('wait_roi') and not counts.get('readback_submit')
        assert counts.get('wait_gpu', 0) or counts.get('wait_submission', 0)
        assert 'readback.finalize_lock_ms' in result['sender_latency_ms']
    live = json.loads((folder / 'live.json').read_text(encoding='utf-8'))
    assert live['stopped'] and not live['field_overflow'] and not live['io_failed']
    metrics = {key: value for key, value in result['sender_latency_ms'].items()
               if key in ('readback.readback_ms', 'readback.map_ms', 'readback.gpu_work_ms',
                          'readback.finalize_lock_ms', 'acquire.lock_ms', 'readback.lock_ms')}
    output = dict(label=label, session=str(folder), counts=counts,
                  rates=result['mean_per_second'], timings=metrics)
    print(json.dumps(output, ensure_ascii=True), flush=True)
    (DESTINATION / (label + '.log')).write_bytes(process.stdout + process.stderr)
    return output


if __name__ == '__main__':
    DESTINATION.mkdir(parents=True, exist_ok=True)
    results = [test(label, arguments) for label, arguments in (
        ('direct-cpu', ['--cpu-uyvy']), ('split-cpu', ['--cpu-uyvy', '--split-capture']),
        ('direct-gpu', ['--gpu-uyvy']), ('direct-rgb', ['--rgb']),
        ('legacy-cpu', ['--cpu-uyvy', '--legacy-capture']))]
    (DESTINATION / 'capture-verification.json').write_text(
        json.dumps(results, indent=2, ensure_ascii=False), encoding='utf-8')
