#!/bin/bash
# host tests of what the kexts share
set -e
cd "$(dirname "$0")"
t=$(mktemp -d); trap 'rm -r "$t"' EXIT
${CXX:-c++} -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -Istub pci_back_test.cpp -o "$t/back"
${CXX:-c++} -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined rx_watch_test.cpp -o "$t/rx" && "$t/rx"
${CXX:-c++} -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined mirror_end_test.cpp -o "$t/me" && "$t/me"
${CXX:-c++} -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined colour_table_test.cpp -o "$t/ct" && "$t/ct"
${CXX:-c++} -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined tx_watch_test.cpp -o "$t/tx" && "$t/tx"
${CXX:-c++} -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -Istub net_card_test.cpp -o "$t/card" && "$t/card"
"$t/back"
python3 -I ../fw_pins.py "$t/pins.c"
${CC:-cc} -Wall -Wextra -Werror -fsanitize=address,undefined -I.. fw_check_test.c ../fw_check.c "$t/pins.c" -o "$t/fw"
# a kext gets the files of its own cards only, and not more than fw_file.cpp has places for
for k in AnathemaWiFi AnxWiFi80211 AnathemaBTFirmware; do python3 -I ../fw_pins.py "$t/$k.c" $k; done
[ "$(grep -c '{ "\(ibt-\|rtl\|BT_RAM_CODE_\|AthrBT_\|ramps_\)' "$t/AnathemaBTFirmware.c")" = "$(grep -c '{ "' "$t/AnathemaBTFirmware.c")" ]
! grep -q '"ibt-' "$t/AnathemaWiFi.c" "$t/AnxWiFi80211.c"
[ "$(sed -n 's/.*kMaxPins = \([0-9]*\).*/\1/p' ../fw_file.cpp)" = "$(sed -n 's/.*<= \([0-9]*\):.*kMaxPins/\1/p' ../fw_pins.py)" ]
"$t/fw" $(python3 -I -c '
import hashlib
for n in (1, 55, 56, 57, 63, 64, 65, 119, 120, 127, 128, 129, 255): print(n, hashlib.sha256(bytes(range(256))[:n]).hexdigest())')
# the list: every card the Wi-Fi drivers take has files, and every file has a card and a licence
python3 -I - <<'P'
import json, plistlib
d = json.load(open("../../../../../crates/anathema-core/data/firmware.json"))
files = {f["file"] for f in d["files"]}
have = [i for c in d["cards"] for i in c.get("pci", []) if not i.startswith("10de:")]
assert len(have) == len(set(have)), "a card twice"
assert files == {f for c in d["cards"] for f in c["files"]}, "a file without a card, or a card with an unknown file"
assert {f["licence"] for f in d["files"]} == {l["name"] for l in d["licences"]}
for k in ("AnathemaWiFi", "AnxWiFi80211"):
    p = plistlib.load(open(f"../../{k}/Info.plist", "rb"))
    ids = {f"{int(m, 16) & 0xffff:04x}:{int(m, 16) >> 16:04x}" for q in p["IOKitPersonalities"].values() for m in q.get("IOPCIMatch", "").split()}
    # intel wi-fi 7 (BE200, BE201) is off without anxwifi7=1 and has no files of its own yet: nobody is asked for any.
    # that the driver leaves these four alone without it: AnathemaWiFi/test/host/test_bz.cpp
    ids -= {"8086:272b", "8086:7740", "8086:4d40", "8086:a840"} - set(have)
    # the same for the 8260 and 8265: off without anxwifi_8000=1 (AnathemaWiFi/test/host/test_mgmt.cpp), their files are not in the list yet
    ids -= {"8086:24f3", "8086:24f4", "8086:24fd"} - set(have)
    # AnxWiFi80211, which people get, takes the cards whose drivers are ready and no others
    want = set(have) if k == "AnathemaWiFi" else {i for c in d["cards"] if c.get("on", True) for i in c.get("pci", []) if i in have}
    assert ids == want, (k, ids ^ want)
# the Bluetooth driver: the same for USB; its class entry stands for all of Realtek's and MediaTek's own
p = plistlib.load(open("../../AnathemaBTFirmware/Info.plist", "rb"))["IOKitPersonalities"].values()
# one row for all ids of a vendor and maker: with one an id they filled the collection's description of its kexts, and there was no collection
rows = [(q["idVendor"], "AnathemaMediaTek" in q, "AnathemaQualcomm" in q) for q in p if "idVendor" in q]
assert len(rows) == len(set(rows)), "two rows for one vendor and maker"
one = [(q["idVendor"], i) for q in p if "idVendor" in q for i in q.get("idProductArray") or [q["idProduct"]]]
assert len(one) == len(set(one)), "an id for two makers"
usb = [i for c in d["cards"] for i in c.get("usb", [])]
ids = {f"{q['idVendor']:04x}:{i:04x}" for q in p if "idVendor" in q for i in q.get("idProductArray") or [q["idProduct"]]} | ({"0bda:0000-ffff", "0e8d:0000-ffff"} if any("AnathemaOwnIdsOnly" in q for q in p) else set())
assert len(usb) == len(set(usb)) and ids == set(usb), ids ^ set(usb)
print("ok,", len(have), "cards,", len(usb), "USB ids,", len(files), "files")
P
bash fw_file_test.sh "$t/file"
