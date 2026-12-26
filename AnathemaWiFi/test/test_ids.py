#!/usr/bin/env python3
"""Both front ends (AnathemaWiFi and AnxWiFi80211) must match the same cards: the back ends are the same code. The BE200's ids were in
one of them only, and macOS then never offered the card to the other. Also: every Intel id has a row in iwl_devices.c."""
import pathlib, plistlib, re, sys
K = pathlib.Path(__file__).resolve().parents[2]
def ids(name):
    p = plistlib.loads((K / name / "Info.plist").read_bytes())["IOKitPersonalities"].values()
    return {int(x, 16) for d in p for x in d.get("IOPCIMatch", "").split()}
a, b = ids("AnathemaWiFi"), ids("AnxWiFi80211")
assert len(a) > 30, f"only {len(a)} ids read"
if a != b: sys.exit("test_ids: in one Info.plist only: " + " ".join(f"{x:08x}" for x in sorted(a ^ b)))
rows = {int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{4})\b", (K / "AnathemaWiFi/src/iwl/iwl_devices.c").read_text())}
none = [x >> 16 for x in a if x & 0xffff == 0x8086 and x >> 16 not in rows]
if none: sys.exit("test_ids: no row in iwl_devices.c: " + " ".join(f"{x:04x}" for x in none))
print(f"test_ids: {len(a)} ids, the same in both front ends")
