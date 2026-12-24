"""Local synthetic NDI integration checks, no remote computer required."""
import ctypes as c
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import xml.etree.ElementTree as ET
from analyze_diagnostics import analyze

ROOT = Path(__file__).resolve().parents[2]
EXE = ROOT / 'build/NDI发射端/ndi_sender.exe'
DLL = EXE.parent / 'Processing.NDI.Lib.x64.dll'

class Source(c.Structure):
    _fields_ = [('name', c.c_char_p), ('url', c.c_char_p)]
class Settings(c.Structure):
    _fields_ = [('source', Source), ('color', c.c_int), ('bandwidth', c.c_int), ('fields', c.c_bool), ('name', c.c_char_p)]
class Video(c.Structure):
    _fields_ = [('width', c.c_int), ('height', c.c_int), ('fourcc', c.c_int), ('n', c.c_int), ('d', c.c_int),
                ('aspect', c.c_float), ('format', c.c_int), ('timecode', c.c_int64), ('data', c.c_void_p),
                ('stride', c.c_int), ('metadata', c.c_char_p), ('timestamp', c.c_int64)]
lib = c.CDLL(str(DLL))
def function(name, result, arguments):
    f = getattr(lib, 'NDIlib_' + name)
    f.restype, f.argtypes = result, arguments
    return f
initialize = function('initialize', c.c_bool, [])
destroy = function('destroy', None, [])
create = function('recv_create_v3', c.c_void_p, [c.POINTER(Settings)])
receive = function('recv_capture_v3', c.c_int, [c.c_void_p, c.POINTER(Video), c.c_void_p, c.c_void_p, c.c_uint])
free = function('recv_free_video_v2', None, [c.c_void_p, c.POINTER(Video)])
close = function('recv_destroy', None, [c.c_void_p])

def test(mode, fps, reconnect=False, rgb=False, duration=None, cpu_uyvy=False, pattern_fps=None, exe=None, pattern_refresh=None, latest_frame=False):
    executable = Path(exe) if exe is not None else EXE
    previous = set(EXE.parent.joinpath('logs').glob('*/session.json'))
    name = (f'DiagnosticCheck-{os.getpid()}-{mode}{fps}-'
            f'{"rgb" if rgb else "uyvy"}-{int(reconnect)}').encode()
    source_name = socket.gethostname().upper().encode() + b' (' + name + b')'
    settings = Settings(Source(source_name, None), 0, 100, False, b'Diagnostic local verifier')
    receiver = create(c.byref(settings))
    assert receiver
    startup = subprocess.STARTUPINFO()
    startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    # Drain output to files: a long reconnect test can fill a PIPE while this
    # thread is receiving video, preventing the sender from finishing.
    output_log, error_log = tempfile.TemporaryFile(), tempfile.TemporaryFile()
    seconds = duration if duration is not None else (14 if reconnect else 7)
    command = [str(executable), '--diagnostic-plaintext', '--'+mode, '--fps', str(fps),
                                '--rgb' if rgb else '--cpu-uyvy' if cpu_uyvy else '--gpu-uyvy',
                                '--seconds', str(seconds), '--name', name.decode()]
    if pattern_fps is not None:
        command += ['--pattern-fps', str(pattern_fps)]
    if pattern_refresh is not None:
        command += ['--pattern-refresh', str(pattern_refresh)]
    if latest_frame:
        command += ['--latest-frame']
    process = subprocess.Popen(command, stdout=output_log,
                               stderr=error_log, startupinfo=startup, creationflags=subprocess.CREATE_NO_WINDOW)
    keys, times = [], []
    maximum_pixel_error = 0
    start = time.monotonic()
    reconnected = False
    try:
        while process.poll() is None:
            assert time.monotonic() - start < seconds + 15, 'Sender did not finish in time'
            if reconnect and not reconnected and len(keys)>50 and time.monotonic() - start > 3:
                close(receiver); receiver = None
                time.sleep(.8)
                receiver = create(c.byref(settings)); assert receiver
                reconnected = True
            video = Video()
            kind = receive(receiver, c.byref(video), None, None, 100)
            if kind != 1:
                continue
            try:
                metadata = ET.fromstring(video.metadata)
                keys.append((metadata.attrib['session'], metadata.attrib['epoch'], metadata.attrib['frame']))
                times.append(time.monotonic())
                assert video.n == fps and video.d == 1
                assert video.width == 416 and video.height == 416
                assert video.fourcc in (int.from_bytes(b'BGRX','little'), int.from_bytes(b'BGRA','little'))
                if mode != 'dxgi' and len(keys) % 64 == 1:
                    tick = int(metadata.attrib['frame']) - 1
                    for x, y in ((64,64), (160,160), (300,300)):
                        pixel = (c.c_ubyte*4).from_address(video.data + y*video.stride + x*4)
                        expected = (tick%256, y%256, x%256)
                        maximum_pixel_error = max(maximum_pixel_error, *(abs(pixel[i]-expected[i]) for i in range(3)))
                    assert maximum_pixel_error <= 12, maximum_pixel_error
            finally:
                free(receiver, c.byref(video))
        process.wait(timeout=5)
        output_log.seek(0); error_log.seek(0)
        output, errors = output_log.read(), error_log.read()
        assert process.returncode == 0, (output, errors)
        sessions = {p for p in set(EXE.parent.joinpath('logs').glob('*/session.json')) - previous
                    if json.loads(p.read_text(encoding='utf-8'))['source_name'] == name.decode()}
        assert len(sessions) == 1
        folder = sessions.pop().parent
        raw=[json.loads(line) for line in (folder/'events.jsonl').read_text(encoding='utf-8').splitlines()]
        first_send=min(e['t_ms'] for e in raw if e['event']=='send_fresh')
        result = analyze(folder, max(2,int(first_send/1000)+1))
        summary = result['writer_summary']
        assert summary['clean_stop'] and not summary['io_failed'] and not summary['trace_dropped']
        assert not result['trace_json_errors'] and not result['duplicate_publish_ids']
        assert not result['published_without_terminal'] and not result['multiple_terminal_ids'] and not result['terminal_without_publish']
        assert bool(result['config']['uyvy']) == (not rgb)
        assert len(keys) >= (1 if latest_frame and mode == 'test-static' else 11), output.decode(errors='replace')
        assert bool(result['config'].get('latest_frame', False)) == latest_frame
        assert result['config']['send_queue_capacity'] == (1 if latest_frame else 3)
        if latest_frame:
            assert summary['counts'].get('send_repeat', 0) == 0
        if mode == 'test-static' and not reconnect:
            assert len(set(keys)) == 1
            assert latest_frame or summary['counts'].get('send_repeat', 0) > 10
        if mode not in ('test-static', 'dxgi') and not reconnect:
            expected = (pattern_fps or fps) if latest_frame else min(pattern_fps or fps, fps)
            assert result['mean_per_second']['send_fresh'] > expected * .85, result['mean_per_second']
        if mode == 'dxgi':
            # An idle desktop can remain unchanged for seconds. Require actual
            # fresh delivery, rather than an arbitrary desktop update rate.
            assert summary['counts'].get('readback', 0) > 0 and len(set(keys)) > 0
            assert not summary['counts'].get('capture_reset')
        if reconnect:
            assert reconnected and len({k[1] for k in keys})>1, summary['counts']
        # Compare genuine received video counts with submit events over settled
        # full one-second windows. Exclude discovery/startup and the partial tail.
        receive_start = times[0] + 1
        receive_seconds = int(times[-1] - receive_start)
        receive_counts = [sum(receive_start+i <= t < receive_start+i+1 for t in times)
                          for i in range(receive_seconds)]
        submit_counts = [e.get('send_fresh', 0) + e.get('send_repeat', 0)
                         for e in result['per_second']
                         if result['skip_seconds'] <= e['second'] < int(result['elapsed_s'])]
        after_fresh_gaps = [b['begin_ms']-a['begin_ms'] for a, b in zip(
            [e for e in raw if e['event'] in ('send_fresh', 'send_repeat')],
            [e for e in raw if e['event'] in ('send_fresh', 'send_repeat')][1:]) if a['event']=='send_fresh']
        report = {'mode': mode, 'latest_frame': latest_frame, 'fps': fps, 'input_pattern_fps': pattern_fps, 'pattern_refresh': pattern_refresh, 'rgb': rgb, 'reconnect': reconnect, 'received': len(keys),
                          'unique_received': len(set(keys)), 'fresh_submitted_fps': result['mean_per_second']['send_fresh'],
                          'maximum_decoded_pixel_error': maximum_pixel_error if mode != 'dxgi' else None,
                          'trace_dropped': summary['trace_dropped'], 'enqueue_ms': summary['trace_enqueue_total_ms'],
                          'send_counts_per_second': submit_counts, 'receive_counts_per_second': receive_counts,
                          'total_submitted_fps': sum(submit_counts)/len(submit_counts) if submit_counts else None,
                          'missed_send_slots': sum(e.get('missed', 0) for e in raw if e['event']=='send_missed_slots'),
                          'after_fresh_50ms_gaps': sum(49 <= gap <= 52 for gap in after_fresh_gaps),
                          'session': str(folder)}
        print(json.dumps(report, ensure_ascii=True), flush=True)
        return report
    finally:
        if process.poll() is None:
            process.terminate(); process.wait(timeout=5)
        if receiver:
            close(receiver)
        output_log.close(); error_log.close()

if __name__ == '__main__':
    assert initialize()
    try:
        results = [test('test-pattern', 240), test('test-jitter', 120),
                   test('test-static', 240), test('test-pattern', 240, True),
                   test('test-pattern', 240, rgb=True), test('dxgi', 240)]
        destination = ROOT / 'NDI/analysis/ndi-readback-fix-20261011'
        destination.mkdir(parents=True, exist_ok=True)
        (destination / 'ndi-integration.json').write_text(json.dumps(results, indent=2), encoding='utf-8')
    finally:
        destroy()
