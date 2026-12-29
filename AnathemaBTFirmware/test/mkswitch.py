#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""mkswitch.py OUT.h: preference files as macOS writes them (binary property lists), for test_switch.c"""
import plistlib, sys
base = {"defaultAirplaneModePowerState": "on", "MajorOSVersion": "27", "OSBuildVersion": "26C62", "SignInstatus": "SignedOut"}
key = "defaultPoweredState"
many = {f"a key that is longer than fifteen {i}": i for i in range(300)}
cases = [("on", {**base, key: "on"}, "ON"), ("off", {**base, key: "off"}, "OFF"), ("no key", base, "UNSET"), ("empty", {}, "UNSET"),
         ("only that", {key: "off"}, "OFF"), ("300 keys", {**many, key: "off"}, "OFF"), ("300 keys, on", {**many, key: "on"}, "ON"),
         ("a truth value", {**base, key: False}, "UNKNOWN"), ("a number", {key: 0}, "UNKNOWN"), ("another word", {key: "offline"}, "UNKNOWN"),
         ("empty word", {key: ""}, "UNKNOWN"), ("the word elsewhere", {"other": key, "off": "off"}, "UNSET"), ("inside another", {"x": {key: "off"}}, "UNSET"),
         ("a list", [key, "off"], "UNKNOWN"), ("16 bit text", {key: "off\u2603"}, "UNKNOWN")]
K = b"\x5f\x10\x13" + key.encode()
def raw(objs, wide=1, ref=1, count=None, top=0, table=None, offs=None):
    """a list put together by hand, right or broken"""
    b, o = b"bplist00", []
    for x in objs:
        o.append(len(b)); b += x
    t = len(b)
    b += b"".join(x.to_bytes(wide, "big") for x in (offs or o))
    return b + bytes([0] * 6 + [wide & 255 if wide else 0, ref]) + (len(objs) if count is None else count).to_bytes(8, "big") + top.to_bytes(8, "big") + (t if table is None else table).to_bytes(8, "big")
ON = [b"\xd1\x01\x02", K, b"\x52on"]
def trailer(b, at, *v): return b[:len(b) - 32 + at] + bytes(v) + b[len(b) - 32 + at + len(v):]
right = raw(ON)
broken = [("by hand", right, "ON"), ("smallest", raw([b"\xd0"]), "UNSET"), ("wide 8, ref 8", raw([b"\xd1" + bytes(7) + b"\x01" + bytes(7) + b"\x02", K, b"\x52on"], 8, 8), "ON"),
          ("count one too many, asked for", raw([b"\xd1\x01\x03", K, b"\x52on"], count=3), "UNKNOWN"),
          ("count beyond the file", raw(ON, count=4), "UNKNOWN"), ("count none", raw(ON, count=0), "UNKNOWN"), ("wide none", trailer(right, 6, 0), "UNKNOWN"),
          ("wide 9", trailer(right, 6, 9), "UNKNOWN"), ("ref none", trailer(right, 7, 0), "UNKNOWN"), ("ref 9", trailer(right, 7, 9), "UNKNOWN"),
          ("table in the head", raw(ON, table=7), "UNKNOWN"), ("table behind the end", raw(ON, table=len(right) - 31), "UNKNOWN"),
          ("top is the table", raw(ON, offs=[len(right) - 35, 11, 33]), "UNKNOWN"), ("top in the head", raw(ON, offs=[7, 11, 33]), "UNKNOWN"),
          ("more pairs than bytes", raw([b"\xdf\x12\x7f\xff\xff\xff"]), "UNKNOWN"), ("pairs just beyond", raw([b"\xd2\x00\x00\x00"]), "UNKNOWN"),
          ("pairs reach far", raw([b"\xdf\x11\x02\x00" + bytes(600)]), "UNKNOWN"), ("count of 8 bytes", raw([b"\xdf\x13" + bytes(8)]), "UNKNOWN"),
          ("count no number", raw([b"\xdf\x50"]), "UNKNOWN"), ("count missing", raw([b"\xdf"]), "UNKNOWN"), ("count cut off", raw([b"\xdf\x12\x00"]), "UNKNOWN"),
          ("count of 4 bytes", raw([b"\xdf\x12\x00\x00\x00\x01\x01\x02", K, b"\x52on"]), "ON"), ("the word runs out", raw([b"\xd1\x01\x02", K, b"\x52o"]), "UNKNOWN")]
with open(sys.argv[1], "w") as f:
    f.write("static const struct { const char *name; enum btswitch is; unsigned n; const unsigned char *b; } cases[] = {\n")
    for name, d, want in cases + broken:
        b = d if isinstance(d, bytes) else plistlib.dumps(d, fmt=plistlib.FMT_BINARY)
        f.write('\t{ "%s", BTSWITCH_%s, %d, (const unsigned char[]){ %s } },\n' % (name, want, len(b), ",".join(map(str, b))))
    f.write("};\n")
