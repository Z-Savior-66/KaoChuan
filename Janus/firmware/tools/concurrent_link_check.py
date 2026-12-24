"""Read-only serial/optional UDP load test; no input or configuration writes."""
import argparse
import json
from pathlib import Path
import time
from protocol_acceptance import SerialTransport, response_body
from raw_udp_link import RawUdpTransport
from serial_monitor import frame, frames, stats


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial-only',action='store_true',help='Never open or send on the network')
    p.add_argument('--adapter')
    p.add_argument('--mac')
    p.add_argument('--seconds',type=float,default=30)
    p.add_argument('--output',type=Path,required=True)
    args=p.parse_args()
    if not args.serial_only and (not args.adapter or not args.mac):
        p.error('--adapter and --mac are required unless --serial-only is selected')
    names=['COM13','COM12']+([] if args.serial_only else ['UDP'])
    transports=[]; trace=[]; errors=[]; snapshots=[[] for _ in names]
    counts=[dict(sent=0,replied=0) for _ in names]
    buffers=[bytearray() for _ in names]; pending=[{} for _ in names]
    started=time.monotonic()
    try:
        transports.append(SerialTransport('COM13',6000000))
        transports.append(SerialTransport('COM12',6000000))
        if not args.serial_only:transports.append(RawUdpTransport(args.adapter,args.mac))
        drain=time.monotonic()+.1
        while time.monotonic()<drain:
            for transport in transports: transport.read()
            time.sleep(.001)
        started=time.monotonic(); next_send=0; iteration=0
        requests=[(0x40,0x82,b''),(0x4c,0x87,b''),(0x41,0x83,b''),(0x4d,0x88,b''),(0x4e,0x89,b'')]
        while True:
            now=time.monotonic()-started
            if now<args.seconds and now>=next_send:
                for i,transport in enumerate(transports):
                    cmd,reply,payload=requests[(iteration+i)%len(requests)]
                    if cmd==0x4e:payload=bytes([iteration&255])
                    seq=(iteration+37*i)&127
                    if seq in pending[i]:errors.append(dict(kind='sequence_reuse',link=names[i],seq=seq))
                    pending[i][seq]=(reply,time.monotonic())
                    wire=frame(cmd,payload,seq)
                    transport.write(wire); counts[i]['sent']+=1
                    trace.append(dict(t=now,link=names[i],tx=wire.hex()))
                iteration+=1; next_send=now+.02
            for i,transport in enumerate(transports):
                data=transport.read()
                if data:
                    trace.append(dict(t=now,link=names[i],rx=data.hex())); buffers[i]+=data
                    for seq,cmd,payload in frames(buffers[i]):
                        if cmd in (0x84,0x85,0x86):continue
                        request=pending[i].pop(seq,None)
                        if request is None:
                            errors.append(dict(kind='unexpected_reply',link=names[i],cmd=cmd,seq=seq));continue
                        try:body=response_body(seq,cmd,payload)
                        except ValueError as e:
                            errors.append(dict(kind='invalid_reply',link=names[i],error=str(e)));continue
                        if cmd!=request[0]:
                            errors.append(dict(kind='wrong_link_or_command',link=names[i],cmd=cmd,expected=request[0]));continue
                        counts[i]['replied']+=1
                        if cmd==0x83:
                            st=stats(body); snapshots[i].append(dict(t=now,**st))
                            if st['enum']!=1 or st['host']!=3 or st['pad']:
                                errors.append(dict(kind='device_state',link=names[i],stats=st))
                            if len(snapshots[i])>1:
                                prev=snapshots[i][-2]
                                if any(st[k]<prev[k] for k in ('hid_ticks','rx_ctl','rx_aux','rx_eth')):
                                    errors.append(dict(kind='counter_reset',link=names[i],stats=st))
                                if st['crc_err']!=prev['crc_err'] or st['drops']!=prev['drops']:
                                    errors.append(dict(kind='new_crc_or_drop',link=names[i],stats=st))
                for seq,request in list(pending[i].items()):
                    if time.monotonic()-request[1]>.5:
                        errors.append(dict(kind='timeout',link=names[i],seq=seq));del pending[i][seq]
            if now>=args.seconds+.6:break
            time.sleep(.001)
    finally:
        for transport in transports:transport.close()
        result=dict(seconds=round(time.monotonic()-started,3),counts=dict(zip(names,counts)),errors=errors,
                    snapshots=dict(zip(names,snapshots)),trace=trace)
        args.output.write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(json.dumps(dict(seconds=result['seconds'],counts=result['counts'],errors=errors,
                          first=[s[:1] for s in snapshots],last=[s[-1:] for s in snapshots])))
    raise SystemExit(bool(errors) or any(c['sent']!=c['replied'] for c in counts))


if __name__=='__main__':main()
