#!/bin/bash
# mutants_rekey.sh: each protection around a key change taken out once; test/host/test_rekey must notice every time.
# From run.sh: OBJS (the driver's C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/iwl/IwlBackend.cpp; H=include/wifi_backend.h
bad=0; n=0
try() {         # FILE, WHAT, the line, what it becomes
	grep -qF -- "$3" "$1" || { echo "mutants_rekey: '$3' is not in $1"; bad=1; return; }
	F=$3 T=$4 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' "$1" > "$t/$1"
	n=$((n + 1))
	if clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined ${HT:+-DHT} -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/iwl" "$t/test/host/test_rekey.cpp" $OBJS -o "$t/m" &&
	    ! ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1; then :; else echo "NOT caught: $2"; bad=1; fi
	cp "$1" "$t/$1"
}
try $B 'the key changes without waiting' 'if (holdTx()) {' 'if (true) {'
try $B 'frames go on while the queue empties' 'txStop(kGateHeld, [] { IOSleep(1); }) && (' '('
try $H 'the gate does not hold' 'int g = txGate, r;' 'int g = txGate == kGateHeld ? kGateKeyed : txGate, r;'
try $H 'up without a key is open' 'keyed ? kGateKeyed : kGateShut' 'keyed ? kGateKeyed : kGateKeyed'
try $B 'after a new key nobody opens' 'txOpen(r ? kGateShut : kGateKeyed);' ''
try $B 'leaving with frames in the queue' 'if (!txEmpty() && !fwDead)' 'if (false)'
try $B 'the answer finds no room' 'if ((ev & ANX_WPA_EV_INSTALL_PTK) && !holdTx())' 'if (false)'
try $B 'no empty frame behind the last one' 'sendNull() == kWiFiOK' 'false'
try $B 'a frame that stays is not thrown away' '(txDrained(2000) || txEmpty())' 'txDrained(2000)'
try $B 'a second is all a new key gets' 'txDrained(2000)' 'txDrained(1000)'
try $B 'what stays after that is taken as gone' 'return txDrained(300);' 'txDrained(300); return true;'
try $B 'the queue gets as long as it likes' '(data && txWaiting() >= txMeter.limit)' 'false'
try $B 'the queue is never measured' '	anx_tx_meter_done(&txMeter, was > txWaiting() ? was - txWaiting() : 0, txWaiting(), txProgressMs);' ''
try $B 'a key message waits for the end of a scan' '(keys ? EV_EAPOL : 0)' '0'
try $B 'a key message ends a scan and is forgotten' '	post(EV_EAPOL);' ''
try $B 'one lost report starts the card anew' 'if (txDrained(300))' 'if (false)'
try $B 'a card that stands still goes on' 'if (txDrained(300))' 'if (true)'
# the gate itself, with real threads: looked at before the frame is counted (some time between the two, so that it shows at once)
python3 - "$H" "$t/$H" <<'P'
import sys
s = open(sys.argv[1]).read(); a = "		__sync_fetch_and_add(&txInside, 1);\n"; b = "		int g = txGate, r;\n"
assert a + b in s
open(sys.argv[2], "w").write(s.replace(a + b, b + "\t\tfor (int i = 0; i < 100; i++) __builtin_ia32_pause();\n" + a))
P
n=$((n + 1))
if clang++ -std=gnu++17 -O2 -w -pthread "$t/test/host/test_gate.cpp" -o "$t/g" && ! timeout 300 "$t/g" > /dev/null 2>&1; then :; else echo "NOT caught: the gate is looked at before the frame is counted"; bad=1; fi
# a frame that is never counted out: the wait must end, and say so
python3 - "$H" "$t/$H" <<'P'
import sys
s = open(sys.argv[1]).read(); a = "__sync_fetch_and_sub(&txInside, 1);"
assert s.count(a) == 1
open(sys.argv[2], "w").write(s.replace(a, "if (eth[0] || g != kGateKeyed || ++gone % 1000) " + a).replace("txInside = 0;", "txInside = 0, gone = 0;"))
P
n=$((n + 1))
if clang++ -std=gnu++17 -O2 -w -pthread "$t/test/host/test_gate.cpp" -o "$t/g" && ! timeout 300 "$t/g" > /dev/null 2>&1; then :; else echo "NOT caught: a frame is never counted out of the gate"; bad=1; fi
[ $bad = 0 ] && echo "mutants_rekey: $n of $n caught"
exit $bad
