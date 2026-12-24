#!/usr/bin/env python3
"""Read-only, deadline-bounded Janus serial soak. No UI or injected input.

One process owns both Janus serial channels. Records every received byte and
tracks query deadlines, duplicate replies, enumeration/counter regressions,
spontaneous protocol-error growth and Windows-side read/write failures.
Short query bursts periodically exercise DMA/stream boundaries on FW >= 1.06.
"""
import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import time
import traceback
import serial
from serial_monitor import frame, frames, stats


def utc():
    return datetime.now(timezone.utc).isoformat()


class Soak:
    def __init__(self, args):
        self.args = args
        self.root = args.output.resolve()
        self.root.mkdir(parents=True, exist_ok=True)
        self.begin_wall = utc()
        self.begin = time.perf_counter()
        self.until = datetime.fromisoformat(args.until).timestamp()
        self.ports = {}
        self.buffers = {p: bytearray() for p in args.ports}
        self.raw = {p: (self.root / (p + ".bin")).open("ab", buffering=0) for p in args.ports}
        self.events = (self.root / "events.jsonl").open("a", encoding="utf-8", buffering=1)
        self.samples = (self.root / "samples.jsonl").open("a", encoding="utf-8", buffering=1)
        self.trace = (self.root / "queries.jsonl").open("a", encoding="utf-8", buffering=1)
        self.pending = {}
        self.last = {}
        self.version = {}
        self.sequence = {p: 0 for p in args.ports}
        self.count = {p: {"sent": 0, "replies": 0, "timeouts": 0, "duplicates": 0,
                          "read_errors": 0, "write_errors": 0} for p in args.ports}
        self.anomalies = 0
        self.latest_anomalies = []
        self.worst_rtt = 0
        self.replied = {}
        self.next_open = {p: 0 for p in args.ports}
        self.log_buffer = {p: bytearray() for p in args.ports}

    def event(self, kind, anomaly=False, **data):
        event = {"utc": utc(), "elapsed": round(time.perf_counter()-self.begin, 6),
                 "kind": kind, "anomaly": anomaly, **data}
        self.events.write(json.dumps(event, ensure_ascii=False) + "\n")
        if anomaly:
            self.anomalies += 1
            self.latest_anomalies = (self.latest_anomalies + [event])[-20:]

    def open_ports(self, now):
        for name in self.args.ports:
            if name in self.ports or now < self.next_open[name]:
                continue
            try:
                self.ports[name] = serial.Serial(name, self.args.baud, timeout=0, write_timeout=.25)
                self.event("port_open", port=name)
            except (serial.SerialException, OSError) as error:
                self.event("port_open_error", anomaly=True, port=name, error=str(error))
                self.next_open[name] = now + 5

    def close_port(self, name, error):
        port = self.ports.pop(name, None)
        if port:
            try:
                port.close()
            except OSError:
                pass
        self.next_open[name] = time.perf_counter() + 5
        self.event("port_lost", anomaly=True, port=name, error=str(error))

    def send(self, name, commands):
        if name not in self.ports:
            return
        now = time.perf_counter()
        packets, requests = [], []
        for cmd in commands:
            seq = self.sequence[name]
            for _ in range(128):
                seq = (seq + 1) & 127
                if not any(key[0] == name and key[1] == seq for key in self.pending):
                    break
            self.sequence[name] = seq
            response = 0x83 if cmd == 0x41 else 0x82
            key = (name, seq, response)
            self.replied.pop(key, None)
            requests.append(key)
            packets.append(frame(cmd, seq=seq))
        data = b"".join(packets)
        try:
            written = self.ports[name].write(data)
            if written != len(data):
                raise serial.SerialException(f"short write: {written}/{len(data)}")
        except (serial.SerialException, OSError) as error:
            self.count[name]["write_errors"] += 1
            self.close_port(name, error)
            return
        for key in requests:
            self.pending[key] = now
        self.count[name]["sent"] += len(requests)
        self.trace.write(json.dumps({"utc": utc(), "port": name, "seqs": [k[1] for k in requests],
                                     "commands": commands}) + "\n")

    def receive_log(self, name, chunk):
        """Only scan bytes outside valid protocol frames for printable logs."""
        log = self.log_buffer[name]
        for byte in chunk:
            if byte == 35:
                log[:] = b"#"
            elif byte == 10:
                if len(log) > 1:
                    text = log.rstrip(b"\r").decode("ascii")
                    initial = time.perf_counter()-self.begin < 2
                    self.event("board_log", port=name, text=text, initial_buffer=initial)
                    if "boot reset=" in text and not initial:
                        self.event("new_boot_log", anomaly=True, port=name, text=text)
                log.clear()
            elif log and (32 <= byte <= 126 or byte == 13) and len(log) < 256:
                log.append(byte)
            else:
                log.clear()

    def receive(self):
        for name, port in list(self.ports.items()):
            try:
                chunk = port.read(16384)
            except (serial.SerialException, OSError) as error:
                self.count[name]["read_errors"] += 1
                self.close_port(name, error)
                continue
            if not chunk:
                continue
            now = time.perf_counter()
            self.raw[name].write(chunk)
            self.buffers[name] += chunk
            for seq, cmd, payload in frames(self.buffers[name], lambda data: self.receive_log(name,data)):
                key = (name, seq, cmd)
                if cmd in (0x82, 0x83):
                    sent = self.pending.pop(key, None)
                    if sent is not None:
                        rtt = now - sent
                        self.worst_rtt = max(self.worst_rtt, rtt)
                        self.count[name]["replies"] += 1
                        self.replied[key] = now
                        if rtt > .1:
                            self.event("slow_reply", port=name, cmd=cmd, seq=seq, rtt_s=round(rtt,6))
                    elif key in self.replied and now-self.replied[key] < 2:
                        self.count[name]["duplicates"] += 1
                        self.event("duplicate_reply", anomaly=True, port=name, cmd=cmd, seq=seq)
                if cmd == 0x82 and len(payload) == 11:
                    self.version[name] = int.from_bytes(payload[:2], "little")
                elif cmd == 0x83 and len(payload) == 48:
                    current = stats(payload)
                    old = self.last.get(name)
                    if old:
                        # Unsigned wrap is valid only near the 32-bit boundary.
                        for counter in ("hid_ticks", "rx_ctl", "rx_aux", "rx_eth"):
                            if current[counter] < old[counter] and old[counter] < 0xFFF00000:
                                self.event("counter_reset", anomaly=True, port=name, counter=counter,
                                           old=old[counter], new=current[counter])
                        if current["crc_err"] > old["crc_err"]:
                            self.event("unexpected_protocol_errors", anomaly=True, port=name,
                                       before=old["crc_err"], after=current["crc_err"])
                        if current["enum"] != old["enum"] or current["host"] != old["host"]:
                            self.event("enumeration_change", anomaly=True, port=name,
                                       old_enum=old["enum"], new_enum=current["enum"],
                                       old_host=old["host"], new_host=current["host"])
                    self.last[name] = current
                    self.samples.write(json.dumps({"utc": utc(), "elapsed": round(now-self.begin,6),
                                                    "port": name, **current}) + "\n")
                elif cmd == 0x81:
                    self.event("unexpected_nak", anomaly=True, port=name, seq=seq, payload=payload.hex())

    def expire(self):
        now = time.perf_counter()
        for key, sent in list(self.pending.items()):
            if now-sent > 2:
                del self.pending[key]
                self.count[key[0]]["timeouts"] += 1
                self.event("query_timeout", anomaly=True, port=key[0], seq=key[1], cmd=key[2])

    def status(self, phase, terminal=False, reason=None):
        value = {"pid": os.getpid(), "started_utc": self.begin_wall, "updated_utc": utc(),
                 "until": self.args.until, "elapsed_s": round(time.perf_counter()-self.begin,3),
                 "phase": phase, "terminal": terminal, "reason": reason,
                 "firmware": self.version, "counts": self.count, "pending": len(self.pending),
                 "worst_rtt_s": round(self.worst_rtt,6), "anomalies": self.anomalies,
                 "latest_anomalies": self.latest_anomalies, "last_stats": self.last}
        temporary = self.root / "status.tmp"
        temporary.write_text(json.dumps(value,ensure_ascii=False,indent=2),encoding="utf-8")
        temporary.replace(self.root / "status.json")

    def run(self):
        next_send = {p: 0 for p in self.args.ports}
        next_version = {p: 0 for p in self.args.ports}
        next_status = 0
        phase = "baseline"
        reason = "deadline"
        self.event("started", pid=os.getpid(), until=self.args.until)
        try:
            while time.time() < self.until:
                now = time.perf_counter()
                elapsed = now-self.begin
                if (self.root / "stop.request").exists():
                    reason = "stop_request"
                    break
                self.open_ports(now)
                # Each 10-minute block starts with a quiet baseline, followed by
                # a 20-second bounded burst profile. Query bytes never inject input.
                position = elapsed % 600
                phase = "motion" if elapsed < self.args.motion_seconds else (
                    "burst" if 60 <= position < 80 else "baseline")
                for index, name in enumerate(self.args.ports):
                    if now >= next_version[name]:
                        self.send(name, [0x40])
                        next_version[name] = now + 30
                    if now >= next_send[name]:
                        if phase == "motion" and index == 0:
                            self.send(name, [0x41])
                            next_send[name] = now + .01
                        elif phase == "burst" and self.version.get(name,0) >= 0x106:
                            self.send(name, [0x40]*8 + [0x41])
                            next_send[name] = now + .1
                        else:
                            self.send(name, [0x41])
                            next_send[name] = now + .2 + index*.03
                self.receive()
                self.expire()
                if now >= next_status:
                    self.status(phase)
                    next_status = now + 1
                time.sleep(.002)
            # Give already transmitted requests their ordinary response window.
            finish = time.perf_counter() + 2.1
            while self.pending and time.perf_counter() < finish:
                self.receive(); self.expire(); time.sleep(.002)
        except BaseException as error:
            reason = "error"
            self.event("process_error", anomaly=True, error=repr(error), traceback=traceback.format_exc())
            raise
        finally:
            self.event("finished", reason=reason)
            self.status(phase, terminal=True, reason=reason)
            for port in self.ports.values():
                port.close()
            for output in [*self.raw.values(), self.events, self.samples, self.trace]:
                output.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--until", required=True, help="ISO timestamp with timezone")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--ports", nargs="+", default=["COM13","COM12"])
    parser.add_argument("--baud", type=int, default=6000000)
    parser.add_argument("--motion-seconds", type=float, default=0)
    Soak(parser.parse_args()).run()
