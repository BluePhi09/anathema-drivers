#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline USB descriptor fixture. Connect only to a private local test socket.

Implements a subset of the published USB redirection wire protocol for the test
device. No physical USB access, host network backend or user traffic.
"""
import socket
import struct
import sys
import time

# Numeric USB fields observed on the high-speed dock, excluding all strings.
DEVICE = bytes.fromhex('1201100200000040da0b5381003101020602')
VENDOR = bytes.fromhex('09022700010100a0af0904000003ffff0000070581020002000705020200020007058303020008')
ECM = bytes.fromhex(
    '09025000020200a0af090400000102060005052400100105240600010d240f0300000000ea05000000'
    '0705830310000809040100000a00000009040101020a0000040705810200020007050202000200')
STRINGS = ['', 'Test', 'Dock fixture', '020000000012', 'Data', 'Control', 'TEST-ONLY']


def descriptor(value):
    kind, index = divmod(value, 256)
    if kind == 1 and index == 0:
        return DEVICE
    if kind == 2 and index < 2:
        return (VENDOR, ECM)[index]
    if kind == 3 and index < len(STRINGS):
        if not index:
            return bytes.fromhex('04030904')
        data = STRINGS[index].encode('utf-16le')
        return bytes((len(data) + 2, 3)) + data
    if kind == 15 and index == 0:
        return bytes.fromhex('050f0c000107100200000000')
    return None


def readn(sock, n):
    buff = bytearray()
    if n > 1048576:
        raise ValueError('unexpected frame length')
    while len(buff) < n:
        part = sock.recv(n - len(buff))
        if not part:
            raise EOFError
        buff.extend(part)
    return bytes(buff)


class Fixture:
    def __init__(self, sock):
        self.sock = sock
        self.hdr = struct.Struct('<III')
        self.ctrl = struct.Struct('<BBBBHHH')
        self.config = 0
        self.alt = 0

    def send(self, kind, body=b'', sequence=0):
        self.sock.sendall(self.hdr.pack(kind, len(body), sequence) + body)

    def endpoints(self):
        types = bytearray([255] * 32)
        intervals = bytearray(32)
        interfaces = bytearray([255] * 32)
        sizes = [0] * 32
        for ep in (0, 16):
            types[ep], sizes[ep] = 0, 64
        if self.config:
            types[19], sizes[19], intervals[19], interfaces[19] = 3, (16 if self.config == 2 else 2), 8, 0
        if self.config == 1 or self.alt == 1:
            for ep in (2, 17):
                types[ep], sizes[ep], interfaces[ep] = 2, 512, self.config - 1
        self.send(5, types + intervals + interfaces + struct.pack('<32H', *sizes) + bytes(128))
        funcs = {0: [], 1: [(0, 255, 255, 0)], 2: [(0, 2, 6, 0), (1, 10, 0, 0)]}[self.config]
        self.send(4, struct.pack('<I', len(funcs)) +
                  b''.join(bytes(x[i] for x in funcs).ljust(32, b'\0') for i in range(4)))

    def setup(self, data, seq):
        ep, req, flags, _, value, index, length = self.ctrl.unpack_from(data)
        reply, status = b'', 0
        if flags == 0x80 and req == 6:
            reply = descriptor(value)
        elif flags & 0x80 and req == 0:
            reply = bytes(2)
        elif flags == 0x80 and req == 8:
            reply = bytes([self.config])
        elif flags == 0x81 and req == 10:
            reply = bytes([self.alt])
        elif flags == 0x21 and req == 0x43:
            print(f'ECM packet filter 0x{value:04x}')
        elif flags & 0x80 or req not in (1, 3, 5):
            reply = None
        if reply is None:
            status, reply = 4, b''
        reply = reply[:length]
        n = len(reply) if flags & 0x80 else (length if not status else 0)
        print(f'control {flags:02x}/{req:02x} {value:04x} {index:04x} n={n} status={status}')
        self.send(100, self.ctrl.pack(ep, req, flags, status, value, index, n) + reply, seq)

    def run(self):
        # A USB 3 root controller also expects streams metadata and 32-bit
        # lengths even though this USB 2 device has no stream-capable endpoint.
        caps = 0x73
        self.send(0, struct.pack('<64sI', b'USB test fixture', caps))
        while True:
            kind, size, seq = self.hdr.unpack(readn(self.sock, self.hdr.size))
            data = readn(self.sock, size)
            if self.hdr.size == 12 and kind != 0:
                raise ValueError('expected a hello first')
            if kind == 0:
                if self.hdr.size != 12 or len(data) < 68 or struct.unpack_from('<I', data, 64)[0] & caps != caps:
                    raise ValueError('unsupported capability set')
                self.hdr = struct.Struct('<IIQ')
                self.endpoints()
                self.send(1, struct.pack('<BBBBHHH', 2, 0, 0, 0, 0x0bda, 0x8153, 0x3100))
                print('USB high-speed fixture ready')
            elif kind == 3:
                self.config = self.alt = 0
                print('reset')
            elif kind in (6, 7):
                if kind == 6:
                    if len(data) != 1 or data[0] not in (0, 1, 2):
                        raise ValueError('unknown configuration')
                    self.config, self.alt = data[0], 0
                    print(f'configuration {self.config}')
                    self.endpoints()
                self.send(8, bytes([0, self.config]), seq)
            elif kind in (9, 10):
                if len(data) != (2 if kind == 9 else 1) or data[0] >= self.config:
                    raise ValueError('unknown interface')
                if kind == 9:
                    if data[1] > data[0]:
                        raise ValueError('unknown alternate setting')
                    if data[0] == 1:
                        self.alt = data[1]
                    print(f'interface {data[0]} alt {data[1]}')
                    self.endpoints()
                self.send(11, bytes([0, data[0], self.alt if data[0] else 0]), seq)
            elif kind == 100:
                self.setup(data, seq)
            elif kind == 15:
                print(f'interrupt IN {data[0]:02x}')
                self.send(17, bytes([0, data[0]]), seq)
                notification = struct.pack('<BBHHH', 0xa1, 0, 1, 0, 0)
                self.send(103, struct.pack('<BBH', 0x83, 0, len(notification)) + notification)
            elif kind in (18, 19):
                mask, = struct.unpack_from('<I', data)
                self.send(20, struct.pack('<IIB', mask, 0, 2), seq)
            elif kind == 101:
                ep, _, low, stream, high = struct.unpack_from('<BBHIH', data)
                length = low | (high << 16)
                if ep == 2:
                    self.send(101, struct.pack('<BBHIH', ep, 0, low, stream, high), seq)
                print(f'bulk endpoint {ep:02x} bytes {length}')
            elif kind not in (16, 21, 24):
                print(f'unhandled packet type {kind} length {size}')


def main(path):
    with socket.socket(socket.AF_UNIX) as sock:
        for _ in range(100):
            try:
                sock.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                time.sleep(0.04)
        else:
            raise TimeoutError('test socket unavailable')
        try:
            Fixture(sock).run()
        except (EOFError, ConnectionResetError, BrokenPipeError):
            pass


if __name__ == '__main__':
    main(sys.argv[1])
