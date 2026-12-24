#!/usr/bin/env python3
"""Npcap UDP test link on the box's default subnet, without OS IP changes.

Uses the existing Ethernet adapter and its MAC. A temporary packet source IP
is ARP-probed first; it is never installed on Windows or saved to the box.
Only Janus/ARP packets are processed, and no capture file is written.
"""
import ctypes as C
import ipaddress
import os
import struct
import time


def checksum(data):
    if len(data) & 1:
        data += b"\0"
    value = sum(struct.unpack("!" + "H" * (len(data) // 2), data))
    while value >> 16:
        value = (value & 65535) + (value >> 16)
    return (~value) & 65535


class PacketHeader(C.Structure):
    _fields_ = [("sec", C.c_long), ("usec", C.c_long),
                ("caplen", C.c_uint32), ("length", C.c_uint32)]


class BpfProgram(C.Structure):
    _fields_ = [("length", C.c_uint), ("instructions", C.c_void_p)]


class RawUdpTransport:
    def __init__(self, adapter, mac, host="192.168.7.2", source="192.168.7.1", port=17890):
        self.mac = bytes.fromhex(mac.replace(":", "").replace("-", ""))
        if len(self.mac) != 6:
            raise ValueError("expected adapter MAC address")
        self.host = ipaddress.IPv4Address(host).packed
        self.source = ipaddress.IPv4Address(source).packed
        self.port, self.source_port = port, 49876
        self.peer = None
        self.counter = 0
        self.pending = []
        self.dll_dir = os.add_dll_directory(r"C:\Windows\System32\Npcap")
        self.pcap = C.CDLL(r"C:\Windows\System32\Npcap\wpcap.dll")
        p = self.pcap
        p.pcap_open_live.argtypes = [C.c_char_p, C.c_int, C.c_int, C.c_int, C.c_char_p]
        p.pcap_open_live.restype = C.c_void_p
        p.pcap_close.argtypes = [C.c_void_p]
        p.pcap_setnonblock.argtypes = [C.c_void_p, C.c_int, C.c_char_p]
        p.pcap_sendpacket.argtypes = [C.c_void_p, C.c_void_p, C.c_int]
        p.pcap_next_ex.argtypes = [C.c_void_p, C.POINTER(C.POINTER(PacketHeader)),
                                  C.POINTER(C.POINTER(C.c_ubyte))]
        p.pcap_compile.argtypes = [C.c_void_p, C.POINTER(BpfProgram), C.c_char_p, C.c_int, C.c_uint32]
        p.pcap_setfilter.argtypes = [C.c_void_p, C.POINTER(BpfProgram)]
        p.pcap_freecode.argtypes = [C.POINTER(BpfProgram)]
        p.pcap_datalink.argtypes = [C.c_void_p]
        error = C.create_string_buffer(256)
        self.handle = p.pcap_open_live(adapter.encode(), 65536, 0, 10, error)
        if not self.handle:
            raise RuntimeError(error.value.decode(errors="replace"))
        try:
            if p.pcap_datalink(self.handle) != 1:
                raise RuntimeError("expected Ethernet capture link")
            program = BpfProgram()
            if p.pcap_compile(self.handle, C.byref(program), f"arp or (udp and port {port})".encode(), 1, 0xFFFFFFFF):
                raise RuntimeError("could not compile capture filter")
            try:
                if p.pcap_setfilter(self.handle, C.byref(program)):
                    raise RuntimeError("could not set capture filter")
            finally:
                p.pcap_freecode(C.byref(program))
            if p.pcap_setnonblock(self.handle, 1, error):
                raise RuntimeError(error.value.decode(errors="replace"))

            # RFC 5227 style probe: SPA 0.0.0.0, target the test source address.
            for _ in range(3):
                self._arp(1, b"\xff" * 6, b"\0" * 4, b"\0" * 6, self.source)
                end = time.monotonic() + .35
                while time.monotonic() < end:
                    for packet in self._packets():
                        if len(packet) >= 42 and packet[12:14] == b"\x08\x06":
                            if packet[28:32] == self.source and packet[22:28] != self.mac:
                                raise RuntimeError("test source IP is already in use; no UDP sent")
                    time.sleep(.002)
            for _ in range(4):
                self._arp(1, b"\xff" * 6, self.source, b"\0" * 6, self.host)
                end = time.monotonic() + .4
                while time.monotonic() < end:
                    self.read()
                    if self.peer:
                        return
                    time.sleep(.002)
            raise RuntimeError("box did not answer ARP on its default IP")
        except Exception:
            self.close()
            raise

    def _send(self, data):
        data = data.ljust(60, b"\0")
        buffer = C.create_string_buffer(data)
        if self.pcap.pcap_sendpacket(self.handle, buffer, len(data)):
            raise RuntimeError("Npcap packet send failed")

    def _arp(self, operation, dest_mac, sender_ip, target_mac, target_ip):
        self._send(dest_mac + self.mac + b"\x08\x06" +
                   struct.pack("!HHBBH", 1, 0x800, 6, 4, operation) +
                   self.mac + sender_ip + target_mac + target_ip)

    def _packets(self):
        for _ in range(256):
            header = C.POINTER(PacketHeader)()
            data = C.POINTER(C.c_ubyte)()
            result = self.pcap.pcap_next_ex(self.handle, C.byref(header), C.byref(data))
            if result == 0:
                return
            if result != 1:
                raise RuntimeError("Npcap capture ended or failed")
            yield C.string_at(data, header.contents.caplen)

    def write(self, data):
        udp_length = 8 + len(data)
        udp = struct.pack("!4H", self.source_port, self.port, udp_length, 0) + data
        pseudo = self.source + self.host + struct.pack("!BBH", 0, 17, udp_length)
        value = checksum(pseudo + udp) or 65535
        udp = udp[:6] + struct.pack("!H", value) + udp[8:]
        self.counter = (self.counter + 1) & 65535
        ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + udp_length, self.counter,
                         0x4000, 64, 17, 0, self.source, self.host)
        ip = ip[:10] + struct.pack("!H", checksum(ip)) + ip[12:]
        self._send(self.peer + self.mac + b"\x08\x00" + ip + udp)

    def read(self):
        for packet in self._packets():
            if len(packet) < 42:
                continue
            if packet[12:14] == b"\x08\x06":
                operation = struct.unpack_from("!H", packet, 20)[0]
                if packet[28:32] == self.host and packet[38:42] == self.source:
                    self.peer = packet[22:28]
                    if operation == 1:
                        self._arp(2, self.peer, self.source, self.peer, self.host)
                continue
            if packet[12:14] != b"\x08\x00":
                continue
            ip = packet[14:]
            ihl = (ip[0] & 15) * 4
            if ip[9] != 17 or ip[12:16] != self.host or ip[16:20] != self.source:
                continue
            if len(ip) < ihl + 8 or checksum(ip[:ihl]):
                continue
            sport, dport, length, udp_crc = struct.unpack_from("!4H", ip, ihl)
            if sport != self.port or dport != self.source_port or len(ip) < ihl + length:
                continue
            udp = ip[ihl:ihl + length]
            pseudo = self.host + self.source + struct.pack("!BBH", 0, 17, length)
            if udp_crc and checksum(pseudo + udp):
                continue
            self.pending.append(udp[8:])
        return self.pending.pop(0) if self.pending else b""

    def close(self):
        if getattr(self, "handle", None):
            self.pcap.pcap_close(self.handle)
            self.handle = None
        if getattr(self, "dll_dir", None):
            self.dll_dir.close()
            self.dll_dir = None
