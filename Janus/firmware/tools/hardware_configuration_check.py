"""Headless, reversible hardware checks; no input, flash writes or reboots.

Requires an idle board started with default settings (subscription off, 500ms
idle timeout). --apply explicitly permits brief USB re-enumeration and runtime
configuration changes. The initial mode/rate/pass and clone are restored.
"""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import threading
import time
from protocol_acceptance import SerialTransport, Suite
from serial_monitor import stats, frames


class CapturedTransport:
    """Drain AUX continuously so enumeration diagnostics survive other probes."""
    def __init__(self, transport):
        self.transport=transport; self.device=transport.device
        self.pending=bytearray(); self.raw=bytearray(); self.capture=[]
        self.lock=threading.Lock(); self.stop=threading.Event(); self.error=None
        self.begin=time.monotonic()
        self.thread=threading.Thread(target=self._receive,daemon=True)
        self.thread.start()

    def _receive(self):
        try:
            while not self.stop.is_set():
                data=self.transport.read()
                if data:
                    with self.lock:
                        self.pending+=data; self.raw+=data
                        self.capture.append(dict(t=time.monotonic()-self.begin,rx=data.hex()))
                self.stop.wait(.001)
        except Exception as error:
            self.error=repr(error)

    def read(self):
        if self.error:raise RuntimeError(self.error)
        with self.lock:
            data=bytes(self.pending); self.pending.clear(); return data

    def write(self,data):
        self.transport.write(data)

    def close(self):
        self.stop.set(); self.thread.join(timeout=2)
        self.transport.close()


def query(suite, command, reply, payload=b'', seconds=.06):
    seq, received = suite.request(command, payload, seconds=seconds)
    return next((p for s,c,p in received if s == seq and c == reply), None)


def snapshot(suite):
    payload=query(suite,0x41,0x83)
    if payload is None:
        raise RuntimeError('stats query did not reply')
    return stats(payload)


def probe(exe, vid, pid):
    p=subprocess.run([str(exe),f'{vid:04x}',f'{pid:04x}'],capture_output=True,timeout=5)
    return json.loads(p.stdout) if p.returncode == 0 else []


def wait_usb(suite, exe, vid, pid, seconds=7):
    end=time.monotonic()+seconds
    while time.monotonic()<end:
        st=snapshot(suite)
        devices=probe(exe,vid,pid)
        if st['enum'] and devices:
            return devices
    raise RuntimeError(f'USB {vid:04x}:{pid:04x} did not return')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apply',action='store_true',required=True)
    parser.add_argument('--skip-modes',action='store_true',help='Continue other checks after a separately recorded mode failure')
    parser.add_argument('--probe',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    args=parser.parse_args()
    control=SerialTransport('COM13',6000000)
    auxiliary=CapturedTransport(SerialTransport('COM12',6000000))
    suite=Suite(control); aux_suite=Suite(auxiliary)
    initial=None; mode=None; clone_ids=None; saved_devices=[]
    observations={}; failure=None
    try:
        suite.collect(.1); aux_suite.collect(.1)
        initial=snapshot(suite)
        version=query(suite,0x40,0x82)
        api=query(suite,0x4c,0x87)
        if version is None or api is None:
            raise RuntimeError('initial version/API query failed')
        mode=api[2]; clone_ids=struct.unpack_from('<HH',version,2)
        if mode != 0 or clone_ids == (0x1189,0x8890):
            raise RuntimeError('expected the previously verified performance clone baseline')
        saved_devices=wait_usb(suite,args.probe,*clone_ids)
        observations['initial_usb']=saved_devices

        try:
            for passmode in range(4):
                suite.request(0x42,bytes([passmode]),ack=True,seconds=.03)
                st=snapshot(suite)
                suite.check('pass_mode_'+str(passmode),st['pass']==passmode,stats=st)
        finally:
            suite.request(0x42,bytes([initial['pass']]),seconds=.03)

        for rate,interval in enumerate((4,3,2,1)):
            suite.request(0x43,bytes([rate]),ack=True,seconds=.7)
            devices=wait_usb(suite,args.probe,*clone_ids)
            intervals=[p['interval'] for d in devices for p in d['pipes'] if p['endpoint'] in (0x81,0x82)]
            suite.check('performance_usb_interval_'+str(rate),
                        len(intervals)==2 and all(i==interval for i in intervals)
                        and snapshot(suite)['rate']==rate,intervals=intervals,expected=interval)
            observations['rate_'+str(rate)]=devices

        if args.skip_modes:
            observations['work_modes_skipped']='Mode failure captured separately; not a pass.'
        for workmode in (() if args.skip_modes else (1,0)):
            suite.request(0x4b,bytes([workmode]),ack=True,seconds=.8)
            devices=wait_usb(suite,args.probe,*clone_ids)
            actual=query(suite,0x4c,0x87)
            cfg=bytes.fromhex(devices[0]['configuration_hex'])
            expected_interfaces=3 if workmode else 4
            suite.check('work_mode_'+str(workmode),actual is not None and actual[2]==workmode
                        and len(cfg)>=9 and cfg[4]==expected_interfaces,
                        api=actual.hex() if actual else None,usb=devices)
            observations['mode_'+str(workmode)]=devices

        _,received=suite.request(0x49,b'\0',ack=True,seconds=.8)
        devices=wait_usb(suite,args.probe,0x1189,0x8890)
        version=query(suite,0x40,0x82)
        suite.check('local_identity_readback',version is not None
                    and struct.unpack_from('<HH',version,2)==(0x1189,0x8890),usb=devices)
        events=[p.hex() for s,c,p in received if c==0x86 and p[:1]==b'\x0b']
        suite.check('local_identity_clone_event',events and events[-1]=='0b00',events=events)
        suite.request(0x49,b'\x01',ack=True,seconds=.8)
        devices=wait_usb(suite,args.probe,*clone_ids)
        version=query(suite,0x40,0x82)
        suite.check('clone_reenable_readback',version is not None
                    and struct.unpack_from('<HH',version,2)==clone_ids,usb=devices)

        # No injected state exists. This checks an idle-guard event and recovery,
        # rather than producing keyboard or mouse actions on the computer.
        suite.request(0x45,struct.pack('<H',120),seconds=.03)
        query(suite,0x40,0x82,seconds=.01)
        received=suite.collect(.28)
        guards=[p for s,c,p in received if c==0x86 and p==b'\x06\0']
        suite.check('idle_guard_event',len(guards)==1,count=len(guards))
        suite.check('first_query_after_idle_guard',query(suite,0x40,0x82) is not None)
        suite.request(0x45,struct.pack('<H',500),seconds=.03)

        _,received=suite.request(0x48,b'\x01',ack=True,seconds=.2)
        events=[p.hex() for s,c,p in received if c==0x86]
        suite.check('subscription_initial_states',
                    any(c==0x84 and len(p)==2 for s,c,p in received)
                    and any(c==0x85 and len(p)==7 for s,c,p in received)
                    and '0c00' in events and '0b01' in events,
                    packets=[(s,c,p.hex()) for s,c,p in received])
        suite.request(0x48,b'\0',seconds=.03)

        for baud in (1000000,3000000,6000000):
            suite.request(0x47,struct.pack('<I',baud),seconds=.03)
            control.device.baudrate=baud; auxiliary.device.baudrate=baud
            suite.collect(.03); aux_suite.collect(.03)
            ctl=query(suite,0x40,0x82); aux=query(aux_suite,0x40,0x82)
            suite.check('both_uart_baud_'+str(baud),ctl is not None and aux==ctl)
            if ctl is None:
                raise RuntimeError('control port baud handshake failed')
    except Exception as error:
        failure=repr(error)
        suite.check('hardware_run_completed',False,error=failure)
    finally:
        recovered=False
        for baud in dict.fromkeys([control.device.baudrate,6000000,3000000,1000000]):
            control.device.baudrate=baud; auxiliary.device.baudrate=baud
            if query(suite,0x40,0x82) is not None:
                recovered=True
                break
        if recovered and initial is not None and mode is not None:
            suite.request(0x48,b'\0',seconds=.03)
            suite.request(0x45,struct.pack('<H',500),seconds=.03)
            suite.request(0x42,bytes([initial['pass']]),seconds=.03)
            suite.request(0x4b,bytes([mode]),seconds=.4)
            suite.request(0x49,b'\x01',seconds=.7)
            suite.request(0x43,bytes([initial['rate']]),seconds=.7)
            suite.request(0x47,struct.pack('<I',6000000),seconds=.03)
            control.device.baudrate=6000000; auxiliary.device.baudrate=6000000
            final=snapshot(suite)
            final_api=query(suite,0x4c,0x87)
            final_usb=wait_usb(suite,args.probe,*clone_ids)
            observations['final_usb']=final_usb; observations['final_stats']=final
            suite.check('initial_runtime_configuration_restored',
                        final['pass']==initial['pass'] and final['rate']==initial['rate']
                        and final_api is not None and final_api[2]==mode
                        and final_usb[0]['configuration_hex']==saved_devices[0]['configuration_hex']
                        and final_usb[0]['device_hex']==saved_devices[0]['device_hex'],stats=final)
        else:
            suite.check('control_link_recovered',False)
        control.close(); auxiliary.close()
        aux_noise=bytearray(); aux_buffer=bytearray(auxiliary.raw)
        aux_packets=[(s,c,p.hex()) for s,c,p in frames(aux_buffer,aux_noise.extend)]
        args.output.with_suffix('.aux.bin').write_bytes(auxiliary.raw)
        args.output.write_text(json.dumps(dict(initial=initial,results=suite.results,
                                              observations=observations,error=failure,
                                              trace=suite.trace,aux_trace=auxiliary.capture,
                                              aux_packets=aux_packets,aux_error=auxiliary.error,
                                              aux_logs=aux_noise.decode('utf-8','replace')),indent=2),encoding='utf-8')
    raise SystemExit(any(not r['passed'] for r in suite.results))


if __name__=='__main__':
    main()
