#!/usr/bin/env python3
"""reglog.py ADDRESS PORT FILE: takes hgt_vfio's register log, writes it down, then answers. Keeps the last two parts of 64 MB."""
import os, socket, sys, time
addr, port, name = sys.argv[1], int(sys.argv[2]), sys.argv[3]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
s.bind((addr, port))
f, size = open(name, "ab", buffering=0), 0
while True:
    d, who = s.recvfrom(256)
    line = b"%.6f %s\n" % (time.time(), d.replace(b"\n", b" "))
    f.write(line)
    size += len(line)
    s.sendto(d.split(b" ", 1)[0], who)
    if size > 64 << 20:
        f.close()
        os.replace(name, name + ".old")
        f, size = open(name, "ab", buffering=0), 0
