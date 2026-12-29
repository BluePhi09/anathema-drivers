#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the offline test device over an anonymous pair of local sockets."""
from contextlib import redirect_stdout
import io
import socket
import struct
import unittest

from usb_fixture import DEVICE, ECM, VENDOR, Fixture, descriptor, readn


class Replay(unittest.TestCase):
    def setUp(self):
        self.device, self.peer = socket.socketpair()
        for sock in (self.device, self.peer):
            sock.settimeout(1)
            self.addCleanup(sock.close)
        self.fixture = Fixture(self.device)
        self.seq = 2**40 + 1

    def hello(self, caps=0x73):
        self.peer.sendall(struct.pack('<III64sI', 0, 68, 0, b'unit test', caps))

    def send(self, kind, body=b''):
        self.peer.sendall(struct.pack('<IIQ', kind, len(body), self.seq) + body)

    def process(self):
        self.peer.shutdown(socket.SHUT_WR)
        with redirect_stdout(io.StringIO()), self.assertRaises(EOFError):
            self.fixture.run()
        self.assertEqual(struct.unpack('<III', readn(self.peer, 12)), (0, 68, 0))
        self.assertEqual(struct.unpack_from('<I', readn(self.peer, 68), 64), (0x73,))
        self.metadata(0)
        self.assertEqual(self.packet(1), bytes.fromhex('02000000da0b53810031'))

    def packet(self, expected, seq=0):
        kind, size, actual = struct.unpack('<IIQ', readn(self.peer, 16))
        self.assertEqual((kind, actual), (expected, seq))
        return readn(self.peer, size)

    def metadata(self, config, alt=0):
        eps = self.packet(5)
        self.assertEqual(len(eps), 288)
        self.assertEqual(eps[160:], bytes(128))  # no streams
        sizes = struct.unpack_from('<32H', eps, 96)
        self.assertEqual(sizes[19], (0, 2, 16)[config])
        bulk = config == 1 or (config == 2 and alt == 1)
        for ep in (2, 17):
            self.assertEqual(eps[ep], 2 if bulk else 255)
            self.assertEqual(eps[64 + ep], config - 1 if bulk else 255)
            self.assertEqual(sizes[ep], 512 if bulk else 0)
        interfaces = self.packet(4)
        self.assertEqual(len(interfaces), 132)
        self.assertEqual(struct.unpack_from('<I', interfaces), (config,))
        if config == 2:
            self.assertEqual(interfaces[36:38], bytes([2, 10]))

    def test_switch_and_reset(self):
        self.hello()
        self.send(6, b'\x01')
        self.send(6, b'\x02')
        self.send(9, b'\x01\x01')
        self.send(3)
        self.send(7)
        self.process()
        for value in (1, 2):
            self.metadata(value)
            self.assertEqual(self.packet(8, self.seq), bytes([0, value]))
        self.metadata(2, 1)
        self.assertEqual(self.packet(11, self.seq), b'\x00\x01\x01')
        self.assertEqual(self.packet(8, self.seq), bytes(2))
        self.assertEqual(self.fixture.alt, 0)

    def test_high_speed_descriptors(self):
        self.hello()
        for value in (0x100, 0x200, 0x201, 0xff00):
            self.send(100, self.fixture.ctrl.pack(128, 6, 128, 0, value, 0, 9))
        self.process()
        for expected in (DEVICE, VENDOR, ECM, None):
            header = self.fixture.ctrl
            frame = self.packet(100, self.seq)
            _, _, _, status, _, _, length = header.unpack_from(frame)
            self.assertEqual(status, 4 if expected is None else 0)
            self.assertEqual(frame[header.size:], (expected or b'')[:9])
            self.assertEqual(length, len(frame) - header.size)
        self.assertEqual(len(DEVICE + VENDOR + ECM), 137)
        self.assertEqual(descriptor(0x303)[2:].decode('utf-16le'), '020000000012')
        self.assertEqual(descriptor(0x306)[2:].decode('utf-16le'), 'TEST-ONLY')

    def test_reject_short_and_legacy_hellos(self):
        for body in (bytes(67), struct.pack('<64sI', b'test', 0x32)):
            self.peer.sendall(struct.pack('<III', 0, len(body), 0) + body)
            with self.assertRaises(ValueError):
                self.fixture.run()

    def test_reject_oversized_packet_and_early_configuration(self):
        with self.assertRaises(ValueError):
            readn(self.peer, 1048577)
        self.peer.sendall(struct.pack('<IIIB', 6, 1, 0, 1))
        with self.assertRaises(ValueError):
            self.fixture.run()
        self.assertEqual(self.fixture.config, 0)


if __name__ == '__main__':
    unittest.main()
