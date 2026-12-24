#!/usr/bin/env python3
"""A fake laptop for QEMU: an SSDT with a battery, AC adapter, lid and embedded controller.

  fake_ssdt.py OUT.aml [--ec]    then: qemu-system-x86_64 ... -acpitable file=OUT.aml

The battery holds 3000 of 4000 mAh and discharges at 1000 mA (so: 75 %, 3 hours). --ec makes _BST read from the
embedded controller instead; QEMU has none, so AnathemaEC must log timeouts and the battery must not appear.
"""
import struct, sys


def pkg(body):
    for width in (1, 2, 3):
        n = len(body) + width
        if n < (0x40 if width == 1 else 1 << (4 + 8 * (width - 1))):
            if width == 1:
                return bytes([n]) + body
            head = [(width - 1) << 6 | (n & 15)] + [(n >> (4 + 8 * i)) & 0xff for i in range(width - 1)]
            return bytes(head) + body
    raise ValueError("too long")


def num(v):
    if v in (0, 1):
        return bytes([v])
    if v < 0x100:
        return bytes([0x0a, v])
    if v < 0x10000:
        return b"\x0b" + struct.pack("<H", v)
    return b"\x0c" + struct.pack("<I", v)


def string(s):
    return b"\x0d" + s.encode() + b"\0"


def name(n, obj):
    return b"\x08" + n.encode() + obj


def method(n, body):
    return b"\x14" + pkg(n.encode() + b"\0" + body)


def package(items):
    return b"\x12" + pkg(bytes([len(items)]) + b"".join(items))


def ret(obj):
    return b"\xa4" + obj


def device(n, *parts):
    return b"\x5b\x82" + pkg(n.encode() + b"".join(parts))


def table(ec):
    ports = b"\x47\x01\x62\0\x62\0\0\x01" + b"\x47\x01\x66\0\x66\0\0\x01" + b"\x79\0"
    region = b"\x5b\x80" + b"ERAM" + b"\x03" + num(0) + num(0x100)
    field = b"\x5b\x81" + pkg(b"ERAM" + b"\x01" + b"BREM" + b"\x10")  # byte access, 16 bits
    bif = package([num(1), num(5000), num(4000), num(1), num(11400), num(400), num(200), num(100), num(100),
                   string("Fake"), string("1"), string("LION"), string("Anathema")])
    state = package([num(1), num(1000), num(3000), num(11400)])
    # _BST from the EC: Return (\_SB.EC0.BREM) as the remaining capacity is enough to force a field read
    bst = ret(state) if not ec else b"\x70" + b"\\\x2f\x03_SB_EC0_BREM" + b"\x60" + ret(state)
    devices = (
        device("EC0_", name("_HID", string("PNP0C09")), name("_STA", num(0x0f)),
               name("_CRS", b"\x11" + pkg(num(len(ports)) + ports)), name("_GPE", num(0x17)), region, field)
        + device("BAT0", name("_HID", string("PNP0C0A")), name("_STA", num(0x1f)),
                 method("_BIF", ret(bif)), method("_BST", bst))
        + device("ADP1", name("_HID", string("ACPI0003")), name("_STA", num(0x0f)), method("_PSR", ret(num(0))))
        + device("LID0", name("_HID", string("PNP0C0D")), name("_STA", num(0x0f)), method("_LID", ret(num(1))))
    )
    scope = b"\x10" + pkg(b"\\_SB_" + devices)
    head = bytearray(struct.pack("<4sIBB6s8sI4sI", b"SSDT", 36 + len(scope), 2, 0, b"ANTHMA", b"FAKELAPT", 1,
                                 b"ANTH", 1))
    out = head + scope
    out[9] = -sum(out) & 0xff
    return bytes(out)


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if a != "--ec"]
    open(args[0], "wb").write(table("--ec" in sys.argv))
