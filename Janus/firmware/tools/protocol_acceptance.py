#!/usr/bin/env python3
"""Hardware protocol acceptance using commands only. No UI or input injection.

Read-only by default: queries, ACK/NAK, CRC recovery, fragmented/coalesced
frames and DMA ring boundaries. --config checks reversible pass-mode changes.
It deliberately does not equate an ACK with successful USB input delivery.
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import socket
import struct
import time
import serial
from serial_monitor import frame, frames, stats


def response_body(seq, cmd, payload):
    """Validate current query sequence echoes before exposing fixed fields."""
    sizes = {0x82: 11, 0x83: 48, 0x87: 3, 0x88: 5, 0x89: 1, 0x8B: 52, 0x8C: 16}
    if cmd == 0x8A:
        if not payload or payload[0] > 8:
            raise ValueError("invalid reject record count")
        size = 1 + 4 * payload[0]
    elif cmd in sizes:
        size = sizes[cmd]
    else:
        return payload
    if len(payload) != size + 1 or payload[-1] != seq:
        raise ValueError("invalid query response length or sequence echo")
    return payload[:-1]


class SerialTransport:
    def __init__(self, port, baud):
        self.device = serial.Serial(port, baud, timeout=0, write_timeout=.5)

    def write(self, data):
        self.device.write(data)

    def read(self):
        return self.device.read(8192)

    def close(self):
        self.device.close()


class UdpTransport:
    def __init__(self, host, port):
        self.device = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.device.connect((host, port))
        self.device.setblocking(False)

    def write(self, data):
        self.device.send(data)

    def read(self):
        try:
            return self.device.recv(8192)
        except BlockingIOError:
            return b""

    def close(self):
        self.device.close()


class Suite:
    def __init__(self, transport):
        self.transport = transport
        self.buffer = bytearray()
        self.seq = 0
        self.trace = []
        self.results = []
        self.invalid_responses = []
        self.begin = time.perf_counter()

    def write(self, data):
        self.trace.append({"t": time.perf_counter() - self.begin, "tx": data.hex()})
        self.transport.write(data)

    def packet(self, cmd, payload=b"", ack=False):
        self.seq = (self.seq + 1) & 127
        return self.seq, frame(cmd, payload, self.seq, ack)

    def collect(self, seconds=.12):
        end = time.perf_counter() + seconds
        received = []
        while time.perf_counter() < end:
            data = self.transport.read()
            if data:
                self.trace.append({"t": time.perf_counter() - self.begin, "rx": data.hex()})
                self.buffer += data
            for seq, cmd, payload in frames(self.buffer):
                try:
                    received.append((seq, cmd, response_body(seq, cmd, payload)))
                except ValueError as error:
                    self.invalid_responses.append({"seq": seq, "cmd": cmd,
                                                   "payload": payload.hex(), "error": str(error)})
            time.sleep(.001)
        return received

    def request(self, cmd, payload=b"", ack=False, seconds=.12):
        seq, packet = self.packet(cmd, payload, ack)
        self.write(packet)
        return seq, self.collect(seconds)

    def check(self, name, passed, **evidence):
        self.results.append({"name": name, "passed": bool(passed), **evidence})
        print(("PASS " if passed else "FAIL ") + name + " " + json.dumps(evidence), flush=True)

    def run(self, config=False, batches=32):
        self.collect(.1)  # discard stale unsolicited data, retaining trace
        seq, received = self.request(0x40)
        versions = [p for s, c, p in received if s == seq and c == 0x82 and len(p) == 11]
        self.check("version_no_ack", len(versions) == 1 and not any(c == 0x80 for _, c, _ in received),
                   packets=[(s, c, p.hex()) for s, c, p in received])
        if not versions:
            seq, received = self.request(0x40)
            versions = [p for s,c,p in received if s == seq and c == 0x82 and len(p) == 11]
            self.check("version_retry", len(versions) == 1,
                       packets=[(s,c,p.hex()) for s,c,p in received])
            if not versions:
                return
        fw, vid, pid, caps, original_pass = struct.unpack("<HHHIB", versions[0])
        self.check("firmware_capabilities", caps == 0x1FF, fw=hex(fw), vid=hex(vid), pid=hex(pid), caps=hex(caps))
        seq, received = self.request(0x40, ack=True)
        self.check("ack_sequence", any(s == seq and c == 0x80 and p == bytes([seq]) for s,c,p in received))
        seq, received = self.request(0x41)
        snapshots = [stats(p) for s,c,p in received if s == seq and c == 0x83 and len(p) == 48]
        self.check("stats_layout_enumeration", len(snapshots) == 1 and snapshots[0]["enum"] == 1,
                   snapshots=snapshots)
        seq, received = self.request(0x7E, ack=True)
        self.check("unsupported_nak", any(s == seq and c == 0x81 and p == bytes([seq,3]) for s,c,p in received))

        seq, packet = self.packet(0x40)
        self.write(packet[:3])
        early = self.collect(.03)
        self.write(packet[3:])
        late = self.collect()
        self.check("split_frame", not any(c == 0x82 and s == seq for s,c,p in early)
                   and sum(c == 0x82 and s == seq for s,c,p in late) == 1)

        seq, packet = self.packet(0x40)
        self.write(b"\x00\xff#acceptance\r\n" + packet)
        received = self.collect()
        self.check("noise_resync", sum(c == 0x82 and s == seq for s,c,p in received) == 1)

        bad_seq, bad = self.packet(0x40)
        good_seq, good = self.packet(0x40)
        self.write(bad[:-1] + bytes([bad[-1] ^ 1]) + good)
        received = self.collect()
        self.check("crc_reject_resync", not any(s == bad_seq and c == 0x82 for s,c,p in received)
                   and sum(s == good_seq and c == 0x82 for s,c,p in received) == 1)

        one, p1 = self.packet(0x40)
        two, p2 = self.packet(0x41)
        self.write(p1 + p2)
        received = self.collect()
        self.check("two_coalesced_frames", sum(s == one and c == 0x82 for s,c,p in received) == 1
                   and sum(s == two and c == 0x83 for s,c,p in received) == 1,
                   packets=[(s,c,len(p)) for s,c,p in received])

        # The old firmware has a confirmed overflow above 106 bytes; never send
        # that repro to old hardware. Offline regression tests cover old code.
        if fw >= 0x106:
            sent, matched, duplicates = 0, 0, 0
            started = time.perf_counter()
            for _ in range(batches):
                packets = [self.packet(0x40) for _ in range(16)]
                expected = {s for s, _ in packets}
                self.write(b"".join(p for _, p in packets))
                received = self.collect(.08)
                counts = Counter(s for s,c,p in received if c == 0x82 and s in expected)
                sent += len(expected)
                matched += sum(min(v, 1) for v in counts.values())
                duplicates += sum(max(v-1, 0) for v in counts.values())
            self.check("coalesced_dma_wrap_stress", sent == matched and duplicates == 0,
                       sent=sent, matched=matched, duplicates=duplicates,
                       seconds=round(time.perf_counter()-started,3))

        # A syntactically valid command with missing required data must not ACK
        # success. Zero-length MOVE cannot generate any movement.
        seq, received = self.request(0x01, ack=True)
        self.check("invalid_payload_nak", any(s == seq and c == 0x81 and p == bytes([seq,2]) for s,c,p in received),
                   packets=[(s,c,p.hex()) for s,c,p in received])

        if fw >= 0x110:
            seq, received = self.request(0x4C)
            api = [struct.unpack("<HB", p) for s,c,p in received
                   if s == seq and c == 0x87 and len(p) == 3]
            self.check("api_work_mode", len(api) == 1 and api[0][0] in (2,3,4) and api[0][1] in (0,1), values=api)
            if fw>=0x115:
                seq, received=self.request(0x52)
                metrics=[struct.unpack('<13I',p) for s,c,p in received if s==seq and c==0x8b and len(p)==52]
                self.check('runtime_performance_layout',len(metrics)==1 and metrics[0][0]==1
                           and metrics[0][1]>=1000000 and metrics[0][9]<=metrics[0][8],values=metrics)
            if api and api[0][0]>=4:
                seq,received=self.request(0x53)
                networks=[p for s,c,p in received if s==seq and c==0x8c and len(p)==16]
                self.check('network_configuration_layout',len(networks)==1 and networks[0][0]==1
                           and struct.unpack_from('<H',networks[0],13)[0]>0,values=[p.hex() for p in networks])
            seq, received = self.request(0x4D)
            buttons = [list(p) for s,c,p in received if s == seq and c == 0x88 and len(p) == 5]
            self.check("button_source_readback", len(buttons) == 1 and all(v <= 3 for v in buttons[0]), values=buttons)
            valid, missed = 0, []
            for key in range(256):
                seq, received = self.request(0x4E, bytes([key]), seconds=.012)
                values = [p[0] for s,c,p in received if s == seq and c == 0x89 and len(p) == 1]
                if len(values) == 1 and values[0] <= 3:
                    valid += 1
                else:
                    missed.append(key)
            self.check("all_key_sources_readback", valid == 256, checked=valid, missed=missed)

            # Inspection confirms these empty payloads cannot produce input,
            # change settings, or schedule maintenance, even on faulty builds.
            for cmd in (0x04,0x13,0x14,0x15,0x24,0x4B,0x4E):
                seq, received = self.request(cmd, ack=True)
                self.check("truncated_nak_%02x" % cmd,
                           any(s == seq and c == 0x81 and p == bytes([seq,2]) for s,c,p in received)
                           and not any(s == seq and c == 0x80 for s,c,p in received),
                           packets=[(s,c,p.hex()) for s,c,p in received])
            seq, received = self.request(0x4F)
            rejects = [p for s,c,p in received if s == seq and c == 0x8A]
            self.check("reject_diagnostics_readback", len(rejects) == 1,
                       records=[p.hex() for p in rejects])
            self.check("query_response_layout_and_echo", not self.invalid_responses,
                       invalid=self.invalid_responses)

        if config:
            try:
                for mode in range(4):
                    self.request(0x42, bytes([mode]), ack=True)
                    seq, received = self.request(0x41)
                    values = [stats(p)["pass"] for s,c,p in received if s == seq and c == 0x83 and len(p) == 48]
                    self.check("pass_config_" + str(mode), values == [mode], readback=values)
            finally:
                self.request(0x42, bytes([original_pass]), ack=True)
                seq, received = self.request(0x41)
                values = [stats(p)["pass"] for s,c,p in received if s == seq and c == 0x83 and len(p) == 48]
                self.check("pass_config_restored", values == [original_pass], readback=values)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--serial")
    group.add_argument("--udp")
    group.add_argument("--raw-adapter")
    parser.add_argument("--raw-mac")
    parser.add_argument("--host", default="192.168.7.2")
    parser.add_argument("--baud", type=int, default=6000000)
    parser.add_argument("--port", type=int, default=17890)
    parser.add_argument("--batches", type=int, default=32)
    parser.add_argument("--config", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if args.serial:
        transport = SerialTransport(args.serial, args.baud)
    elif args.raw_adapter:
        from raw_udp_link import RawUdpTransport
        transport = RawUdpTransport(args.raw_adapter, args.raw_mac, host=args.host, port=args.port)
    else:
        transport = UdpTransport(args.udp, args.port)
    suite = Suite(transport)
    try:
        suite.run(config=args.config, batches=args.batches)
    finally:
        transport.close()
        args.output.write_text(json.dumps({"results": suite.results, "trace": suite.trace}, indent=2), encoding="utf-8")
    raise SystemExit(any(not test["passed"] for test in suite.results))


if __name__ == "__main__":
    main()
