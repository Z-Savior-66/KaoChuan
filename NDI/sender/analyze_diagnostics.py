"""Read a completed or interrupted diagnostic session; never assumes remote delivery.
Usage: python analyze_diagnostics.py PATH_TO_SESSION [--skip-seconds 20]
"""
import argparse
import collections
import json
from pathlib import Path


def analyze(folder, skip_seconds=20):
    config = json.loads((folder / 'session.json').read_text(encoding='utf-8'))
    counts = collections.Counter()
    buckets = collections.defaultdict(collections.Counter)
    timings = collections.defaultdict(list)
    acquired, ready, published, terminal = set(), set(), set(), collections.Counter()
    duplicates, parse_errors = [], []
    end = 0
    for number, line in enumerate((folder / 'events.jsonl').open(encoding='utf-8'), 1):
        try:
            event = json.loads(line)
        except json.JSONDecodeError:
            parse_errors.append(number)
            continue
        name = event['event']
        time = event['t_ms'] / 1000
        end = max(end, time)
        key = (event['epoch'], event['frame'])
        counts[name] += 1
        bucket = buckets[int(time)]
        bucket[name] += 1
        if name == 'acquire':
            acquired.add(key)
            bucket['desktop_updates'] += event['accumulated']
            bucket['desktop_merged'] += max(0, event['accumulated'] - 1)
        elif name == 'readback':
            ready.add(key)
        elif name == 'publish':
            if key in published:
                duplicates.append(list(key))
            published.add(key)
        if name in ('send_fresh', 'drop_mailbox', 'drop_pending') or (
            name.startswith('discard_') and name.endswith(('_mailbox', '_pending'))
        ):
            terminal[key] += 1
        if time >= skip_seconds:
            for field, value in event.items():
                if field in ('duration_ms', 'lock_ms', 'call_ms', 'enqueue_ms', 'map_ms',
                             'copy_ms', 'gpu_work_ms', 'readback_ms', 'source_age_ms',
                             'source_gap_ms', 'ready_to_take_ms', 'capture_to_send_ms',
                             'ready_to_send_ms', 'oversleep_ms', 'convert_ms', 'queue_delay_ms',
                             'roi_gpu_ms', 'before_map_ms', 'since_staging_submit_ms',
                             'copy_only_ms', 'unmap_ms', 'finalize_lock_ms', 'owner_wait_ms', 'copy_submit_ms', 'flush_ms') and value >= 0:
                    timings[name + '.' + field].append(value)

    def describe(values):
        values.sort()
        def p(q): return values[min(len(values)-1, int((len(values)-1)*q))]
        return dict(n=len(values), mean=sum(values)/len(values), p50=p(.5),
                    p95=p(.95), p99=p(.99), max=values[-1], over_4_167ms=sum(v > 1000/240 for v in values))

    summary_path = folder / 'summary.json'
    saved = json.loads(summary_path.read_text(encoding='utf-8')) if summary_path.exists() else None
    # Only full one-second buckets after the chosen warmup, never the partial tail.
    selected = [buckets.get(t, collections.Counter()) for t in range(skip_seconds, int(end))]
    fields = ('desktop_updates', 'desktop_merged', 'acquire', 'readback', 'publish',
              'send_fresh', 'send_repeat', 'drop_readback', 'drop_mailbox', 'drop_pending')
    result = {
        'config': config, 'elapsed_s': end, 'skip_seconds': skip_seconds,
        'full_seconds_analyzed': len(selected),
        'mean_per_second': {k: sum(v[k] for v in selected)/len(selected) if selected else None for k in fields},
        'counts_all': dict(counts), 'writer_summary': saved,
        'trace_json_errors': parse_errors, 'duplicate_publish_ids': duplicates,
        'published_without_terminal': 0 if config['capture_only'] else len(published - terminal.keys()),
        'multiple_terminal_ids': [list(k) for k, n in terminal.items() if n != 1],
        'terminal_without_publish': [list(k) for k in terminal.keys() - published],
        'sender_latency_ms': {k: describe(v) for k, v in timings.items()},
        'per_second': [{'second': t, **dict(v)} for t, v in sorted(buckets.items())],
        'limitations': [
            'Sender async submission is not remote receive/decode/delivery.',
            'Changing foreground/scene/settings changes the workload; correlate system.jsonl.',
            'A CPU-ready frame may be intentionally overwritten for low latency or target FPS.',
            'GPU completion wait includes queueing and notification; it is not just copy execution.',
            'Network counters cover the adapter, including unrelated traffic.',
            'Nonzero trace_dropped, io_failed or JSON errors make accounting incomplete.',
        ],
    }
    (folder / 'analysis.json').write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding='utf-8')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('session', type=Path)
    parser.add_argument('--skip-seconds', type=int, default=20)
    args = parser.parse_args()
    result = analyze(args.session, args.skip_seconds)
    print(json.dumps({k: result[k] for k in ('elapsed_s', 'full_seconds_analyzed', 'mean_per_second',
                                            'published_without_terminal', 'multiple_terminal_ids',
                                            'trace_json_errors')}, indent=2))
