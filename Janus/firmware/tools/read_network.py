"""Read current Janus network settings over serial. Never changes configuration or input."""
import argparse
import json
from pathlib import Path
import struct
from protocol_acceptance import SerialTransport,Suite
from hardware_configuration_check import query


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--serial',default='COM13');p.add_argument('--baud',type=int,default=6000000)
    p.add_argument('--output',type=Path,required=True);args=p.parse_args()
    transport=SerialTransport(args.serial,args.baud);suite=Suite(transport)
    try:
        version=query(suite,0x40,0x82);api=query(suite,0x4c,0x87)
        if version is None or api is None:raise RuntimeError('version/API query did not reply')
        api_version=struct.unpack_from('<H',api)[0]
        result=dict(firmware=hex(struct.unpack_from('<H',version)[0]),api=api_version,supported=api_version>=4)
        if result['supported']:
            payload=query(suite,0x53,0x8c)
            if payload is None or len(payload)!=16 or payload[0]!=1:raise RuntimeError('invalid network response')
            address=lambda start:'.'.join(str(v) for v in payload[start:start+4])
            result.update(ip=address(1),gateway=address(5),mask=address(9),port=struct.unpack_from('<H',payload,13)[0],
                          stack_ready=bool(payload[15]&1),link_present=bool(payload[15]&2))
        args.output.write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8')
        print(json.dumps(result,ensure_ascii=False))
    finally:transport.close()


if __name__=='__main__':main()
