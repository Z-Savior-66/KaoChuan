#!/usr/bin/env python3
"""Janus command/config checks with read-only USB IOCTL observations, no UI.

No input events are injected. Temporarily changes rates, pass modes, identity,
timeout and baud, restoring the observed initial pass/rate and default identity,
6M baud/500ms timeout. --persistence performs deliberate software reboots and
leaves a saved baseline configuration. Use on a dedicated acceptance setup.
"""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import time
import serial
from protocol_acceptance import Suite, SerialTransport
from serial_monitor import frame, stats


def snapshot(suite):
    seq, received = suite.request(0x41)
    return next((stats(p) for s,c,p in received if s == seq and c == 0x83 and len(p) == 48), None)


def wait_enumerated(suite, seconds=8):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = snapshot(suite)
        if value and value["enum"]:
            return value
    raise RuntimeError("USB did not enumerate before timeout")


def probe(exe):
    result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=8)
    return json.loads(result.stdout) if result.returncode == 0 else []


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default="COM13")
    parser.add_argument("--aux", default="COM12")
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--persistence", action="store_true")
    args = parser.parse_args()
    transport = SerialTransport(args.serial, 6000000)
    suite = Suite(transport)
    initial = snapshot(suite)
    if not initial:
        raise RuntimeError("No initial stats response")
    original_pass, original_rate = initial["pass"], initial["rate"]
    try:
        for mode in range(4):
            suite.request(0x42, bytes([mode]), ack=True)
            value = snapshot(suite)
            suite.check("pass_mode_" + str(mode), value and value["pass"] == mode, stats=value)
        suite.request(0x42, bytes([original_pass]))

        expected = {0: (1000,4), 1: (2000,3), 2: (4000,2), 3: (8000,1)}
        for rate, (hz, interval) in expected.items():
            suite.request(0x43, bytes([rate]), ack=True, seconds=.8)
            wait_enumerated(suite)
            descriptors = probe(args.probe)
            intervals = [p["interval"] for d in descriptors for p in d["pipes"]]
            suite.check("usb_interval_" + str(hz), bool(intervals) and all(n == interval for n in intervals),
                        descriptors=descriptors, expected=interval)
            first = snapshot(suite)
            begin = time.monotonic()
            # Queries keep the command channel alive; no input is generated.
            while time.monotonic() - begin < 1.2:
                last = snapshot(suite)
            elapsed = time.monotonic() - begin
            actual = (last["hid_ticks"] - first["hid_ticks"]) / elapsed
            suite.check("usb_submitted_rate_" + str(hz), .7 * hz < actual < 1.2 * hz,
                        actual_hz=round(actual,1), requested_hz=hz)
        suite.request(0x43, bytes([original_rate]), seconds=.8)
        wait_enumerated(suite)

        suite.request(0x49, struct.pack("<BHH", 0, 0x1189, 0x8891), ack=True, seconds=1)
        wait_enumerated(suite)
        actual = probe(args.probe)
        seq, received = suite.request(0x40)
        ids = [(struct.unpack_from("<H",p,2)[0], struct.unpack_from("<H",p,4)[0])
               for s,c,p in received if s == seq and c == 0x82 and len(p) == 11]
        suite.check("local_identity_usb", any(d["pid"] == 0x8891 for d in actual), descriptors=actual)
        suite.check("local_identity_version_readback", ids == [(0x1189,0x8891)], ids=ids)
        suite.request(0x49, struct.pack("<BHH", 0, 0x1189, 0x8890), seconds=1)
        wait_enumerated(suite)

        # Clone is tested as an identity claim only. No arbitrary descriptors or
        # input are sent. Compare protocol claims against actual enumerated ID.
        seq, clone_response = suite.request(0x49, b"\x01", ack=True, seconds=1)
        clone_unsupported = any(s == seq and c == 0x81 and p == bytes([seq,3]) for s,c,p in clone_response)
        wait_enumerated(suite)
        actual = probe(args.probe)
        seq, received = suite.request(0x40)
        ids = [(struct.unpack_from("<H",p,2)[0], struct.unpack_from("<H",p,4)[0])
               for s,c,p in received if s == seq and c == 0x82 and len(p) == 11]
        actual_ids = [(d["vid"],d["pid"]) for d in actual]
        suite.check("clone_explicitly_unsupported" if clone_unsupported else "clone_identity_claim_matches_usb",
                    len(ids) == 1 and ids[0] in actual_ids,
                    protocol_ids=ids, usb_ids=actual_ids, feature_unsupported=clone_unsupported)
        suite.request(0x49, struct.pack("<BHH",0,0x1189,0x8890), seconds=1)
        wait_enumerated(suite)

        suite.request(0x45, struct.pack("<H", 120))
        suite.collect(.05)
        start = time.monotonic()
        suite.write(frame(0x40, seq=113))
        observed = []
        until = start + .35
        while time.monotonic() < until:
            for s,c,p in suite.collect(.01):
                if c == 0x86 and p == b"\x06\0":
                    observed.append(time.monotonic()-start)
        suite.check("idle_timeout_event", len(observed) == 1 and .10 <= observed[0] < .22, seconds=observed)
        seq, received = suite.request(0x40)
        suite.check("first_command_after_timeout", any(s == seq and c == 0x82 for s,c,p in received))
        suite.request(0x45, struct.pack("<H",500))

        with serial.Serial(args.aux,6000000,timeout=0,write_timeout=.5) as aux:
            for baud in (3000000,1000000,6000000):
                seq, packet = suite.packet(0x47, struct.pack("<I",baud))
                suite.write(packet)
                # The MCU changes both channels. Update both CH346 channels.
                time.sleep(.02)
                transport.device.baudrate = baud
                aux.baudrate = baud
                suite.collect(.1)
                seq, received = suite.request(0x40)
                passed = any(s == seq and c == 0x82 for s,c,p in received)
                suite.check("baud_" + str(baud), passed)
                if not passed:
                    raise RuntimeError("baud handshake failed; stop before persistence")

        if args.persistence:
            suite.request(0x43,b"\x02",seconds=.8)
            wait_enumerated(suite)
            suite.request(0x50,ack=True,seconds=.5)
            suite.request(0x61,seconds=2.5)
            saved = wait_enumerated(suite)
            suite.check("save_reboot_rate", saved["rate"] == 2, stats=saved)
            suite.request(0x43,bytes([original_rate]),seconds=.8)
            suite.request(0x42,bytes([original_pass]))
            suite.request(0x50,ack=True,seconds=.5)
            suite.request(0x61,seconds=2.5)
            restored = wait_enumerated(suite)
            suite.check("persistent_baseline_restored", restored["rate"] == original_rate
                        and restored["pass"] == original_pass, stats=restored)
    finally:
        # On a transport failure, try each possible baud to restore the baseline.
        recovered = False
        for baud in dict.fromkeys([transport.device.baudrate,6000000,3000000,1000000]):
            transport.device.baudrate = baud
            seq, received = suite.request(0x40)
            if any(s == seq and c == 0x82 for s,c,p in received):
                recovered = True
                break
        if recovered:
            suite.request(0x45,struct.pack("<H",500))
            suite.request(0x42,bytes([original_pass]))
            suite.request(0x49,struct.pack("<BHH",0,0x1189,0x8890),seconds=.8)
            suite.request(0x43,bytes([original_rate]),seconds=.8)
            suite.write(frame(0x47,struct.pack("<I",6000000)))
            time.sleep(.03)
            transport.device.baudrate = 6000000
        suite.check("command_link_recovered", recovered)
        transport.close()
        args.output.write_text(json.dumps({"initial":initial,"results":suite.results,"trace":suite.trace},indent=2),encoding="utf-8")
    raise SystemExit(any(not r["passed"] for r in suite.results))


if __name__ == "__main__":
    main()
