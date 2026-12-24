"""Compare actual DXGI readback paths without recording pixels or sending video.

The desktop workload is uncontrolled: these results validate the readback change,
not a game FPS claim. Each case writes its normal detailed diagnostic session.
"""
import json
from pathlib import Path
import subprocess
from analyze_diagnostics import analyze

ROOT = Path(__file__).resolve().parents[2]
EXE = ROOT / 'build/NDI发射端/ndi_sender.exe'


def test(fmt, polling):
    previous = set(EXE.parent.joinpath('logs').glob('*/session.json'))
    args = [str(EXE), '--capture-only', '--seconds', '8', '--size', '416',
            '--rgb' if fmt == 'RGB' else '--gpu-uyvy']
    if polling:
        args.append('--polling-readback')
    result = subprocess.run(args, capture_output=True, timeout=25,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    assert result.returncode == 0, result.stdout.decode(errors='replace')
    sessions = set(EXE.parent.joinpath('logs').glob('*/session.json')) - previous
    assert len(sessions) == 1
    folder = sessions.pop().parent
    analysis = analyze(folder, 2)
    summary = analysis['writer_summary']
    counts = analysis['counts_all']
    assert summary['clean_stop'] and not summary['io_failed'] and not summary['trace_dropped']
    assert not analysis['trace_json_errors'] and not analysis['duplicate_publish_ids']
    assert counts.get('acquire', 0) > 0 and counts.get('readback', 0) > 0
    assert not counts.get('capture_reset') and not counts.get('acquire_error')
    assert counts['acquire'] == (counts['readback'] + counts.get('drop_readback', 0)
                                 + counts.get('discard_staging', 0))
    assert counts['readback'] == counts['publish']
    log = folder.joinpath('performance.log').read_text(encoding='utf-8')
    if not polling and 'fence then finalize Map' in log:
        assert not counts.get('map_busy') and not counts.get('wait_ready_retry')
    samples = [json.loads(line) for line in folder.joinpath('system.jsonl').read_text(encoding='utf-8').splitlines()]
    output = dict(format=fmt, polling=polling, session=str(folder), counts=counts,
                  rates=analysis['mean_per_second'], timings=analysis['sender_latency_ms'],
                  system_samples=samples)
    print(json.dumps({k: output[k] for k in ('format', 'polling', 'session', 'rates')}, ensure_ascii=True), flush=True)
    print(json.dumps({k: v for k, v in output['timings'].items()
                      if k in ('readback.readback_ms', 'readback.map_ms', 'acquire.lock_ms')}, ensure_ascii=True), flush=True)
    return output


if __name__ == '__main__':
    results = [test(fmt, polling) for fmt, polling in
               [('RGB', True), ('RGB', False), ('UYVY', True), ('UYVY', False)]]
    destination = ROOT / 'NDI/analysis/ndi-readback-fix-20261011'
    destination.mkdir(parents=True, exist_ok=True)
    (destination / 'readback-comparison.json').write_text(
        json.dumps(results, indent=2, ensure_ascii=False), encoding='utf-8')
