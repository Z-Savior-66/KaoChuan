#!/usr/bin/env python3
"""Read-only Janus serial stability monitor; no UI or injected input.

Writes raw serial evidence and a JSON summary. Polls stats on the control port
while independently collecting AUX logs, detecting firmware counter resets.
"""
import argparse
import json
from pathlib import Path
import re
import struct
import time
import serial


def crc16(data):
    crc = 65535
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xA001 if crc & 1 else 0)
    return crc


def frame(cmd, payload=b"", seq=0, ack=False):
    body = bytes([len(payload), (seq & 127) | (128 if ack else 0), cmd]) + payload
    return b"\xa5\x5c" + body + struct.pack("<H", crc16(body))


def frames(buffer, on_noise=None):
    while True:
        start = buffer.find(b"\xa5\x5c")
        if start < 0:
            # Retain only a possible fragmented first sync byte.
            discard = len(buffer) - (1 if buffer[-1:] == b"\xa5" else 0)
            if on_noise and discard:
                on_noise(bytes(buffer[:discard]))
            del buffer[:discard]
            return
        if on_noise and start:
            on_noise(bytes(buffer[:start]))
        del buffer[:start]
        if len(buffer) < 7:
            return
        n = buffer[2] + 7
        if buffer[2] > 64:
            del buffer[0]
            continue
        if len(buffer) < n:
            return
        packet = bytes(buffer[:n])
        if crc16(packet[2:-2]) != int.from_bytes(packet[-2:], "little"):
            del buffer[0]
            continue
        del buffer[:n]
        yield packet[3] & 127, packet[4], packet[5:-2]


def stats(payload):
    values = struct.unpack("<H6B10I", payload)
    return dict(zip(["fw", "pass", "rate", "active", "enum", "host", "pad",
                     "rx_ctl", "rx_aux", "rx_eth", "crc_err", "drops", "inj_sent",
                     "real_sent", "kbd_sent", "hid_ticks", "idle_ms"], values))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--control", default="COM13")
    parser.add_argument("--aux", default="COM12")
    parser.add_argument("--baud", type=int, default=6000000)
    parser.add_argument("--seconds", type=float, default=30)
    parser.add_argument("--interval", type=float, default=.2,
                        help="stats query interval in seconds; 0 = passive log capture")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    ports = [serial.Serial(args.control, args.baud, timeout=0, write_timeout=.25),
             serial.Serial(args.aux, args.baud, timeout=0, write_timeout=.25)]
    buffers = [bytearray(), bytearray()]
    raw_files = [args.output.with_suffix("." + port.port + ".bin").open("wb") for port in ports]
    begin = time.monotonic()
    next_send = 0
    seq = 0
    samples, logs = [], []
    text_buffer = bytearray()
    try:
        while time.monotonic() - begin < args.seconds:
            now = time.monotonic() - begin
            if args.interval > 0 and now >= next_send:
                ports[0].write(frame(0x41, seq=seq))
                seq = (seq + 1) & 127
                next_send += args.interval
            for i, port in enumerate(ports):
                chunk = port.read(8192)
                raw_files[i].write(chunk)
                buffers[i] += chunk
                if i == 1:
                    text_buffer += chunk
                    while b"\r\n" in text_buffer:
                        line, _, rest = text_buffer.partition(b"\r\n")
                        text_buffer[:] = rest
                        pos = line.find(b"#")
                        if pos >= 0:
                            logs.append({"t": round(now, 6), "text": line[pos:].decode("ascii", "replace")})
                for sq, cmd, payload in frames(buffers[i]):
                    if i == 0 and cmd == 0x83 and len(payload) == 48:
                        samples.append({"t": round(now, 6), "seq": sq, **stats(payload)})
            time.sleep(.001)
    finally:
        for port, out in zip(ports, raw_files):
            port.close()
            out.close()
    resets = [b["t"] for a, b in zip(samples, samples[1:]) if
              b["hid_ticks"] < a["hid_ticks"] or b["rx_ctl"] < a["rx_ctl"]]
    result = {"seconds": args.seconds, "samples": samples, "logs": logs,
              "counter_resets": resets,
              "max_reply_gap_s": max((b["t"] - a["t"] for a, b in zip(samples, samples[1:])), default=None)}
    args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps({"samples": len(samples), "counter_resets": resets,
                      "max_reply_gap_s": result["max_reply_gap_s"],
                      "first": samples[:1], "last": samples[-1:], "logs": logs}, ensure_ascii=False))


if __name__ == "__main__":
    main()
