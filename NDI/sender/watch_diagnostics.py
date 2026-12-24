"""Read live sender snapshots without starting capture or changing settings.

Each displayed rate is labeled with its measurement window. Raw events remain
available for exact frame accounting; NDI submission is not remote delivery.
"""
import argparse
import json
import time
from pathlib import Path


def read_system(folder):
    path=folder/'system.jsonl'
    with path.open('rb') as stream:
        stream.seek(0,2)
        stream.seek(max(0,stream.tell()-65536))
        lines=stream.read().splitlines()
    for line in reversed(lines):
        try:
            return json.loads(line)
        except (json.JSONDecodeError,UnicodeDecodeError):
            continue
    return {}


def snapshot(folder,previous=None):
    live=json.loads((folder/'live.json').read_text(encoding='utf-8'))
    config=json.loads((folder/'session.json').read_text(encoding='utf-8'))
    system=read_system(folder)
    rates={}
    if previous and previous['session']==live['session']:
        seconds=(live['t_ms']-previous['t_ms'])/1000
        if seconds>0:
            for key in ('acquire','readback','send_fresh','send_repeat','drop_readback','drop_mailbox','drop_pending'):
                rates[key]=(live['counts'].get(key,0)-previous['counts'].get(key,0))/seconds
    roles=live.get('thread_roles',{})
    threads={item['tid']:item.get('cpu_ms') for item in system.get('threads',[])}
    result={
        'session':live['session'],'build':config['build'],'pid':live['pid'],
        'snapshot_s':live['t_ms']/1000,'stopped':live['stopped'],
        'format':config['color_conversion'],'target_fps':config['target_fps'],
        'window_ms':live['window_ms'],'window_rates':live['rates'],
        'since_previous_rates':rates,'capture_setup':live.get('capture_setup',{}),
        'thread_scheduling':live.get('thread_scheduling',{}),
        'timings_ms':live['timings_ms'],
        'foreground':system.get('foreground_process'),
        'system_sample_age_ms':live['t_ms']-system.get('t_ms',live['t_ms']),
        'gpu':system.get('gpus'),'sender_cpu_cores':system.get('sender_cpu_cores'),
        'system_cpu_percent':system.get('system_cpu_percent'),
        'available_memory_mb':system.get('available_memory_mb'),
        'commit_total_mb':system.get('commit_total_mb'),
        'thread_cpu_ms':{role:threads.get(tid) for role,tid in roles.items()},
        'network':system.get('network'),
        'diagnostic_health':{k:live.get(k) for k in ('trace_dropped','field_overflow','io_failed','live_write_errors')},
    }
    return live,result


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root',type=Path,default=Path('C:/Users/Administrator/Desktop/NDI发射端-UI加密'))
    parser.add_argument('--session',type=Path)
    parser.add_argument('--seconds',type=float,default=0)
    parser.add_argument('--interval',type=float,default=5)
    args=parser.parse_args()
    if not 0<=args.seconds<=60 or args.interval<1:
        parser.error('--seconds must be 0..60 and --interval at least 1')
    deadline=time.monotonic()+args.seconds
    previous=None
    while True:
        try:
            folder=args.session
            if folder is None:
                paths=list((args.root/'logs').glob('*/live.json'))
                if not paths:
                    raise FileNotFoundError('No live diagnostic snapshot yet; start the diagnostic sender')
                folder=max(paths,key=lambda path:path.stat().st_mtime_ns).parent
            live,result=snapshot(folder,previous)
            print(json.dumps(result,ensure_ascii=True),flush=True)
            previous=live
        except (FileNotFoundError,PermissionError,json.JSONDecodeError) as error:
            print(json.dumps({'status':'waiting','reason':str(error)},ensure_ascii=True),flush=True)
        if time.monotonic()>=deadline:
            break
        time.sleep(min(args.interval,max(0,deadline-time.monotonic())))
