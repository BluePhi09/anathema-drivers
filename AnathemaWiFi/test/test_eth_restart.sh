#!/bin/bash
# The Ethernet front end's own restart code, taken out of the source, over a card that fails in all the ways a card may.
# SPDX-License-Identifier: BSD-3-Clause      test_eth_restart.sh FOLDER-FOR-THE-PROGRAM [COMPILER FLAGS]
# MUTANTS=1: also takes out one cure at a time; the test must then fail
set -e; cd "$(dirname "$0")"; t=$1; shift
one() {         # SOURCE PROGRAM
	body() { awk -v f="$1" 'index($0, f) == 1 {on=1} on {print} on && /^}/ {n++; exit} END {exit !n}' "$2"; }
	{ for f in 'void AnathemaWiFi::startFailed(' 'void AnathemaWiFi::joinTick(' 'IOReturn AnathemaWiFi::applyPower(' 'void AnathemaWiFi::radioBlocked(' \
		'void AnathemaWiFi::fatalError(' 'void AnathemaWiFi::stop('; do body "$f" "$1"; done; } > "$t/eth_restart.inc"
	${CXX:-clang++} -std=gnu++17 -Wall -Werror "${flags[@]}" -I"$t" test_eth_restart.cpp -o "$2"
}
flags=("$@"); src=../AnathemaWiFi.cpp
one $src "$t/test_eth_restart"; "$t/test_eth_restart"
[ -n "$MUTANTS" ] || exit 0
mutant() {      # NAME OLD NEW
	python3 -I - "$src" "$t/eth_mutant.cpp" "$2" "$3" <<'P'
import sys
a, b, old, new = sys.argv[1:]; s = open(a).read(); assert s.count(old) == 1, (s.count(old), old); open(b, "w").write(s.replace(old, new))
P
	one "$t/eth_mutant.cpp" "$t/eth_mutant"
	if timeout 60 "$t/eth_mutant" > /dev/null 2>&1; then echo "eth restart: mutant NOT caught: $1"; exit 1; else echo "eth restart: mutant caught: $1"; fi
}
mutant "a good start forgets the short runs" 'shortRuns.startedWell(uptimeMs());' 'shortRuns.anew();'
mutant "a join shortens the pause" 'if (restartAt > ms) {' 'if (0) {'
mutant "a failed start counts as a failed run too" 'if (powerWanted && !restartFails) {' 'if (powerWanted) {'
mutant "switched off, and started again by us" '	if (!on)
		restartAt = 0;
' ''
mutant "a failure from before the switch" 'cardFailed = cardMayRun = false;        /*' '/*'
mutant "never tries again" 'if (unsigned wait = anxRestartWait(++restartFails))' 'if (unsigned wait = 0)'
mutant "the timer released before the backend" '		workLoop->removeEventSource(joinTimer);
' '		workLoop->removeEventSource(joinTimer);
		OSSafeReleaseNULL(joinTimer);
'
mutant "a failure before there is a timer" '	(code == kWiFiErrSlept ? cardMayRun : cardFailed) = true;       /* slept: nothing failed */
	if (joinTimer)
' '	(code == kWiFiErrSlept ? cardMayRun : cardFailed) = true;       /* slept: nothing failed */
'
mutant "packets after the interface is gone" '		be->powerOff();                 /*' '		; /*'
mutant "a try goes on while the driver goes away" '		workLoop->removeEventSource(joinTimer);
' ''
mutant "switched on, a start that fails is the last" '			startFailed();                  /*' '			; /*'
mutant "a sleep counts as a failure" 'code == kWiFiErrSlept ?' 'false ?'
mutant "given up, and still so after a sleep" '		cardMayRun = false;
		restartFails = 0;' '		cardMayRun = false;'
