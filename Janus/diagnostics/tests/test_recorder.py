"""Exercise the actual Windows recorder against a read-only UDP firmware simulator."""
import argparse
import json
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import threading
import time
import zipfile


def crc16(data):
    crc = 65535
    for value in data:
        crc ^= value
        for _ in range(8):
            crc = (crc >> 1) ^ (0xA001 if crc & 1 else 0)
    return crc


def frame(cmd, seq, data):
    body = bytes((len(data), seq & 127, cmd)) + data
    return b'\xa5\x5c' + body + struct.pack('<H', crc16(body))


class Board:
    def __init__(self, api, disconnect=False, reject_stats=False):
        self.api = api
        self.disconnect = disconnect
        self.reject_stats = reject_stats
        self.commands = []
        self.generation = 7
        self.changed = False
        self.start = time.monotonic()
        self.stop = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(.1)
        self.port = self.sock.getsockname()[1]
        self.thread = threading.Thread(target=self.run)
        self.thread.start()

    def response(self, cmd, seq, q):
        assert cmd in (0x40, 0x41, 0x4C, 0x52, 0x54), hex(cmd)
        self.commands.append(cmd)
        echo = bytes((seq & 127,))
        fw = 0x120 if self.api >= 6 else 0x119
        if cmd == 0x40:
            return 0x82, struct.pack('<HHHIB', fw, 0x1189, 0x8890, 0, 0) + echo
        if cmd == 0x4C:
            return 0x87, struct.pack('<HB', self.api, 0) + echo
        if self.disconnect and time.monotonic()-self.start > 2:
            return None
        if cmd == 0x41:
            if self.reject_stats:
                return 0x81, echo + bytes((5,))
            return 0x83, struct.pack('<H6B10I', fw, 0, 3, 0, 1, 3, 0, *([1]*10)) + echo
        if cmd == 0x52:
            return 0x8B, struct.pack('<13I', 1, 200000000, *([0]*11)) + echo
        assert self.api >= 6, 'new diagnostics requested from old firmware'
        page, device, iface, ep, offset, expected = struct.unpack('<4BHI', q)
        status, data = 0, b''
        generation = self.generation if device == 1 else 0
        if device != 1 and page:
            status = 1
        elif expected and expected != generation:
            status = 2
        elif page == 0:
            data = struct.pack('<12I', 1, 0, 0, 10, 125, 125, 0, 2, 0, 100,
                               int((time.monotonic()-self.start)*1000), 200000000)
        elif page == 1:
            desc = bytearray(18)
            desc[0] = 18
            struct.pack_into('<HH', desc, 8, 0x0B05, 0x1234)
            data = bytes((1, 1, 3, 1)) + desc + bytes((2, 0))
        elif page in (2, 3):
            descriptor = bytes((generation,))*150
            if page == 3 and offset and not self.changed:
                self.changed = True
                self.generation += 1
                generation = self.generation
                status = 2
            else:
                data = struct.pack('<H', len(descriptor)) + descriptor[offset:offset+49]
        elif page == 6:
            if iface or ep:
                status = 1
            else:
                data = bytes((1, 1, 3, 1, 1, 2, 0, 0, 1, 2, 64, 0, 1, 1))
        elif page in (4, 5):
            words = [0]*24
            words[0] = int((time.monotonic()-self.start)*1000)
            words[1] = words[0]//2
            words[7:9] = [22, 1100]
            words[12] = words[1]
            words[18] = 2
            data = struct.pack('<12I', *words[0 if page == 4 else 12:12 if page == 4 else 24])
        elif page == 7:
            data = struct.pack('<6I', 1, 0, 100, 100, 10, 1000)
        else:
            status = 4
        return 0x8D, struct.pack('<6BHI', 1, page, device, iface, ep, status, offset, generation) + (data if status == 0 else b'') + echo

    def run(self):
        while not self.stop.is_set():
            try:
                raw, addr = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            assert raw[:2] == b'\xa5\x5c' and crc16(raw[2:-2]) == int.from_bytes(raw[-2:], 'little')
            answer = self.response(raw[4], raw[3], raw[5:-2])
            if answer:
                self.sock.sendto(frame(answer[0], raw[3], answer[1]), addr)

    def close(self):
        self.stop.set()
        self.thread.join()
        self.sock.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='janus-diagnostic-test-') as folder:
        for api, disconnected, rejected, seconds in ((7, False, False, 9), (6, False, False, 9), (5, False, False, 3), (6, True, False, 20), (5, False, True, 6)):
            board = Board(api, disconnected, rejected)
            output = Path(folder)/f'客户诊断-{api}-{disconnected}-{rejected}.zip'
            try:
                result = subprocess.run([str(args.exe.resolve()), '--capture-udp', '127.0.0.1',
                                         str(board.port), str(seconds), str(output), '3'], timeout=25)
                assert result.returncode == 0, result.returncode
            finally:
                board.close()
            with zipfile.ZipFile(output) as archive:
                assert archive.testzip() is None
                records = [json.loads(row) for row in archive.read('session.jsonl').decode().splitlines()]
                assert 'summary.txt' in archive.namelist()
                assert any(r['type'] == 'session' and r['api'] == api for r in records)
                assert records[-1]['type'] == 'end'
                assert all(r['stage'] == 'both' for r in records)
                if api == 5:
                    assert 0x54 not in board.commands
                    if rejected:
                        assert records[-1]['rejections'] == 3 and records[-1]['timeouts'] == 0 and records[-1]['reason']
                elif not disconnected:
                    assert any(r['type'] == 'endpoint' and r['generation'] == 8 for r in records)
                    assert records[-1]['stale_replies'] >= 1
                    descriptors = [r for r in records if r['type'] == 'descriptor' and r['page'] == 3]
                    assert descriptors and all(bytes.fromhex(r['bytes_hex']) == bytes((r['generation'],))*150 for r in descriptors)
                else:
                    assert records[-1]['timeouts'] >= 3 and records[-1]['reason']
            assert not output.with_suffix('.zip.jsonl').exists()
            print(f'PASS: API {api}, disconnect={disconnected}, rejected={rejected}, ZIP CRC/JSON/readonly/stages/generations checked')


if __name__ == '__main__':
    main()
