#!/bin/bash
# mutants_groupkey.sh: each rule about a new group key taken out once; test/host/test_groupkey must notice every time.
# From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	F=$2 perl -0ne 'exit(index($_, $ENV{F}) < 0)' $B || { echo "mutants_groupkey: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -0pe 'substr($_, index($_, $ENV{F}), length $ENV{F}) = $ENV{T}' $B > "$t/$B"
	n=$((n + 1))
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_groupkey.cpp" $OBJS -o "$t/m" ||
	    { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'the numbers are not looked at' 'known && anx_ccmp_replay_check(&rxGtk[gtkBeside ? keyId : idx], ctr, pn)' 'known'
try 'not looked at when the chip names no key' 'known && anx_ccmp_replay_check(&rxGtk[gtkBeside ? keyId : idx], ctr, pn)' 'known && (!keyId || anx_ccmp_replay_check(&rxGtk[gtkBeside ? keyId : idx], ctr, pn))'
try 'not looked at when the chip names the key' 'known && anx_ccmp_replay_check(&rxGtk[gtkBeside ? keyId : idx], ctr, pn)' 'known && (keyId || anx_ccmp_replay_check(&rxGtk[gtkBeside ? keyId : idx], ctr, pn))'
try 'a chip that names no key is not believed' '(keyId == idx || !keyId)' '(keyId == idx)'
try 'a wrong key number is believed' '(keyId == idx || !keyId)' '(keyId >= 0)'
try 'the numbers never start anew' '(!gone || (same && gtkSays != kGtkNamed) ? kGtkGoOn : same ? kGtkSame : kGtkAlone)' '(had ? kGtkGoOn : kGtkAlone)'
try 'the same key starts anew' '(!gone || (same && gtkSays != kGtkNamed) ? kGtkGoOn : same ? kGtkSame : kGtkAlone)' '(!gone ? kGtkGoOn : kGtkAlone)'
try 'anew though the old key is still there' '(!gone || (same && gtkSays != kGtkNamed) ? kGtkGoOn : same ? kGtkSame : kGtkAlone)' '(same ? kGtkSame : kGtkAlone)'
try 'the old key stays in the chip' 'gone = removeGroupKey() == kWiFiOK;' ';'
try 'the ring is not read before' 'b->rxRing(b->rx[1]);' ';'
try 'no rest for the last frames' 'IOSleep(kGroupKeyRestMs);       /* a frame that was' ';       /* a frame that was'
try 'the same key is put in again' 'if (same && idx == gtkIdx && gtkIn)' 'if (false)'
try 'a refused key counts as put in' 'gtkIn = !r;' 'gtkIn = true;'
try 'the start number is ignored' $'uint64_t start = rsc ? anx_ccmp_pn_le(rsc) : 0;\n\tbool had' $'uint64_t start = 0;\n\tbool had'
try 'a new key wipes the pairwise numbers' 'anx_ccmp_replay_reset(&b->rxGtk[i], from);' 'anx_ccmp_replay_reset(&b->rxGtk[i], from); anx_ccmp_replay_reset(&b->rxPtk, 0);'
try 'frames to us alone go by the group numbers' 'anx_ccmp_replay_check(&rxPtk, ctr, pn)' 'anx_ccmp_replay_check(&rxGtk[1], ctr, pn)'
try 'the old key always goes' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays == kGtkNamed;' '*beside = false;'
try 'the old key always stays' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays == kGtkNamed;' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx;'
try 'it stays though the chip has said nothing' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays == kGtkNamed;' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays != kGtkStrict;'
try 'it stays though the new one has its number' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays == kGtkNamed;' '*beside = had && !same && gtkIn && idx && idx < 4 && gtkSays == kGtkNamed;'
try 'the same key beside itself' '*beside = had && !same && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays == kGtkNamed;' '*beside = had && gtkIn && idx && idx < 4 && idx != gtkIdx && gtkSays == kGtkNamed;'
try 'a 0 is overlooked' 'bool odd = !keyId || (gtkBeside ? !(gtkGiven >> keyId & 1) : keyId != idx);' 'bool odd = keyId && (gtkBeside ? !(gtkGiven >> keyId & 1) : keyId != idx);'
try 'another number is overlooked' 'bool odd = !keyId || (gtkBeside ? !(gtkGiven >> keyId & 1) : keyId != idx);' 'bool odd = !keyId;'
try 'what the chip said is forgotten at a key' 'if (b->gtkSays == kGtkNamed)' 'if (true)'
try 'a number shown once is enough for all keys' 'if (b->gtkSays == kGtkNamed)' 'if (false)'
try 'a refused replay shows the number' 'else if (fresh && keyId == idx && gtkSays' 'else if (keyId == idx && gtkSays'
try 'a 0 is believed with two keys in the chip' 'gtkBeside ? keyId && (gtkOpen >> keyId & 1) : idx >= 0 && (keyId == idx || !keyId)' 'gtkBeside ? !keyId || (gtkOpen >> keyId & 1) : idx >= 0 && (keyId == idx || !keyId)'
try 'frames of an older key of that number are taken meanwhile' 'gtkOpen &= ~(1 << idx);' ';'
try 'no rest before the number is opened' 'IOSleep(kGroupKeyRestMs);               /*' ';               /*'
try 'the number opens though the chip refused the key' $'\tif (!taken) {' $'\tif (false) {'
try 'after a refused key the old one stays again' $'\t\tgtkSays = kGtkStrict;\n\t\tIOSimple' $'\t\tIOSimple'
try 'a new number goes on with the old numbers' $'if (!beside)\n\t\tfor (auto &g' $'if (false)\n\t\tfor (auto &g'
try 'the last numbers of the old key are lost' $'if (!beside)\n\t\tfor (auto &g' $'if (true)\n\t\tfor (auto &g'
try 'the new join remembers the chip'\''s words' $'\tgtkSays = kGtkSilent;\n\tgtkBeside = false;' $'\tgtkBeside = false;'
try 'the last network'\''s keys count until the first of the new one' $'\tgtkBeside = false;\n\tgtkGiven = gtkOpen = gtkNew = 0;' 'gtkGiven = gtkNew = 0;'
try 'the new join remembers the numbers' 'gtkGiven = gtkOpen = gtkNew = 0;' 'gtkOpen = gtkNew = 0;'
low='bool low = gtkNew && keyId != gtkNew && pn <= gtkFrom;'
try 'the new key'\''s start counts for its own number only' "$low" 'bool low = false;'
try 'the start itself is above the start' "$low" "${low/<=/<}"
try 'the old key'\''s frames wait for ever' $'\tif (fresh && keyId == gtkNew)\n\t\tgtkNew = 0;\n' ''
try 'the start counts only once the chip has answered' $'\t\tgtkNew = idx; ' $'\t\tif (0) gtkNew = idx; '
[ $bad = 0 ] && echo "mutants_groupkey: $n of $n caught"
exit $bad
