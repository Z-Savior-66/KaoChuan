"""Read-only serial runtime counters; no input, configuration, Flash or reset."""
import argparse
import json
from pathlib import Path
import struct
import time
from protocol_acceptance import SerialTransport, Suite
from hardware_configuration_check import query


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial',default='COM13');parser.add_argument('--samples',type=int,default=3)
    parser.add_argument('--output',type=Path,required=True);args=parser.parse_args()
    if not 1<=args.samples<=300:parser.error('samples must be 1..300')
    transport=SerialTransport(args.serial,6000000);suite=Suite(transport);records=[]
    try:
        suite.collect(.1);version=query(suite,0x40,0x82);api=query(suite,0x4c,0x87)
        if version is None or api is None:raise RuntimeError('version/API did not reply')
        firmware=struct.unpack_from('<H',version)[0];api_version=struct.unpack_from('<H',api)[0]
        if api_version>=3:
            for _ in range(args.samples):
                payload=query(suite,0x52,0x8b)
                if payload is None:raise RuntimeError('performance query did not reply')
                names=('schema','clock_hz','idle_samples','idle_max_cycles','rx_overruns','rx_discarded_bytes',
                       'tx_dma_chunks','tx_dma_bytes','fast_requests','fast_commits','fast_max_cycles','poll_samples','poll_max_gap_cycles')
                data=dict(zip(names,struct.unpack('<13I',payload)))
                if data['schema']!=1:raise RuntimeError('unknown schema')
                if data['clock_hz']:
                    for field in ('idle_max','fast_max','poll_max_gap'):
                        data[field+'_us']=1e6*data[field+'_cycles']/data['clock_hz']
                records.append(data)
                if len(records)<args.samples:time.sleep(.5)
        result=dict(firmware=hex(firmware),api=api_version,mode=api[2],supported=api_version>=3,
                    scope='internal service counters, not host-to-action latency',records=records,trace=suite.trace)
        args.output.write_text(json.dumps(result,indent=2),encoding='utf-8');print(json.dumps({k:v for k,v in result.items() if k!='trace'}))
    finally:transport.close()


if __name__=='__main__':main()
