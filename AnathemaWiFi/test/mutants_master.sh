#!/bin/bash
# mutants_master.sh: bus mastering at the wrong moment, in every maker's driver; test/host/test_master must notice each time.
# From run.sh: OI OM OQ OR (the C objects per maker), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
. test/judge.sh
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
bad=0; n=0
build() { clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -D$1 -I"$INC" -I"$t/src/crypto" -I"$t/src/$2" "$t/test/host/test_master.cpp" $3 -o "$t/m"; }
run() { ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > "$t/out" 2>&1; }
try() {         # MAKER FILE, the text, what it becomes, [which occurrence]
	local k=${5:-1} dir o; dir=$(cut -d/ -f2 <<< "$2")
	case $1 in INTEL) o=$OI;; MEDIATEK) o=$OM;; QUALCOMM) o=$OQ;; *) o=$OR;; esac
	F=$3 T=$4 K=$k perl -0pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T}; $k = $ENV{K} } $i = -1; while ($k--) { $i = index($_, $f, $i + 1); last if $i < 0 } $i >= 0 or die "not there\n"; substr($_, $i, length $f) = $t' "$2" > "$t/$2" ||
	    { echo "mutants_master: '$3' ($k) is not in $2"; bad=1; cp "$2" "$t/$2"; return; }
	n=$((n + 1))
	if ! build $1 $dir "$o"; then echo "does not build: $1 $3 ($k)"; bad=1
	else ASAN_OPTIONS=detect_leaks=0 judge "$1 '$3' ($k)" "$t/out" 300 "$t/m" || bad=1; fi
	cp "$2" "$t/$2"
}
# without a mutant every one passes, or "caught" would mean nothing
for m in "INTEL iwl $OI" "MEDIATEK mt76 $OM" "QUALCOMM qwx $OQ" "REALTEK rtw89 $OR"; do
	set -- $m; def=$1 dir=$2; shift 2
	build $def $dir "$*" && run || { echo "mutants_master: $def fails without a mutant"; exit 1; }
done
I=src/iwl/IwlBackend.cpp M=src/mt76/Mt76Backend.cpp Q=src/qwx/QwxBackend.cpp R=src/rtw89/rtw89_xnu.cpp
G='anaPCIQuiet(pci);'
try INTEL $I $'	stopMaster();\n	swReset();\n	if (irqIndex' '	if (irqIndex'
for k in 2 3 4; do try INTEL $I "$G" ';' $k; done
try INTEL $I 'anaPCIMaster(pci, !gate.late());' ';'
try INTEL $I $'	irqSwitch(true);\n	poller' $'	anaPCIMaster(pci, true);\n	irqSwitch(true);\n	poller'
try INTEL src/iwl/gen1/IwlGen1.inc "$G" ';'
try MEDIATEK $M $'		wfsysReset();\n		wr(MT' '		wr(MT'
for k in 2 3 4; do try MEDIATEK $M "$G" ';' $k; done
try MEDIATEK $M $'	resetRings();\n	IOLockLock(evLock);\n	fwDied = false;\n	IOLockUnlock(evLock);\n	anaPCIMaster(pci, !gate.late());' $'	anaPCIMaster(pci, true);\n	resetRings();\n	IOLockLock(evLock);\n	fwDied = false;\n	IOLockUnlock(evLock);'
try MEDIATEK $M 'case kIOMessageSystemWillRestart:' ''
try QUALCOMM $Q '*reset = was | 1;' ''
try QUALCOMM $Q $'*reset = was & ~1u;' ''
for k in 2 4; do try QUALCOMM $Q "$G" ';' $k; done
try REALTEK $R '*haxi = (was | 1u << 17) & ~(1u << 15 | 1u << 7);' ''
try REALTEK $R 'anaPCIQuiet(card.pci);' ';' 2
try REALTEK $R 'anaPCIQuiet(card.pci);' ';' 3
try REALTEK $R 'on && card.polling' 'on'
try REALTEK $R $'	if (card.polling)\n		card.poller->setTimeoutMS(storming' '		card.poller->setTimeoutMS(storming'
try REALTEK $R '	if (card.loose) {' '	if (false) {'
try REALTEK $R '!anaPCIOff(card.pci) && card.ran' '!anaPCIOff(card.pci)'
try REALTEK $R '!anaPCIOff(card.pci) && card.ran' '(anaPCIQuiet(card.pci), false)'
# the last word at unload, and the memory of a card that doesn't confirm it (shared/pci_quiet.h, the last thing in the destructors)
P=../shared/pci_quiet.h
for m in INTEL MEDIATEK QUALCOMM REALTEK; do
	C='anaPCICommand(pci, 0x400);'
	try $m $P "$C" ''
	try $m $P "$C" 'anaPCIQuiet(pci);'
	try $m $P "$C" 'anaPCICommand(pci, anaPCIRead16(pci, kIOPCIConfigCommand) | 0x400);'
	try $m $P 'return !(is & ~0x400) && id && id != 0xffff;' 'return is != 0xffff;'
	try $m $P ' && id && ' ' && '
	# a card taken out in order: asked through the bridge, and believed no more than any other
	try $m $P 'return pci->isInactive() ? pci->configRead16(pci->space, reg) : pci->configRead16(reg);' 'return pci->configRead16(reg);'
	try $m $P 'if (pci->isInactive()) pci->configWrite16(pci->space, kIOPCIConfigCommand, command);' 'if (pci->isInactive()) ;'
	try $m $P 'return !(is & ~0x400)' 'return pci->isInactive() || !(is & ~0x400)'
done
for m in INTEL MEDIATEK QUALCOMM; do try $m $P '(is & ~0x400)' '(is ^ 0x400)'; done
for m in "INTEL $I" "MEDIATEK $M" "QUALCOMM $Q"; do
	try $m 'anaPCIOff(pci)' '(anaPCIQuiet(pci), true)'
	try $m 'anaPCIOff(pci)' '(anaPCIOff(pci), true)'
done
for m in "INTEL $I" "MEDIATEK $M"; do try $m '!anaPCIOff(pci) && ran' '!anaPCIOff(pci)'; done
try QUALCOMM $Q '!off && (ran || leftLoose)' '!off'
try QUALCOMM $Q '(ran || leftLoose)' 'ran'
for m in "INTEL $I" "MEDIATEK $M"; do try $m '	if (loose) {' '	if (false) {'; done
try INTEL $I $'	for (auto &b : left)\n		freeDma(b);' ''
try INTEL src/iwl/gen1/IwlGen1.inc 'leave(cmdRing);' 'freeDma(cmdRing);'
try INTEL src/iwl/gen1/IwlGen1.inc 'for (auto &b : paging) leave(b);' ''
try QUALCOMM $Q '	if (!loose)' '	if (true)'
# sleep, shutdown and restart while a start runs (start_gate.h)
W=src/mlme/start_gate.h
for m in INTEL MEDIATEK QUALCOMM; do
	try $m $W 'busy() && ms' 'false && ms'
	try $m $W 'return state == kLate;' 'return false;'
	for k in 1 2; do try $m $W '			slept = true;'  ';' $k; done
	try $m $W '		if (!asleep)' '		if (true)'
done
for m in "INTEL $I" "MEDIATEK $M" "QUALCOMM $Q"; do
	try $m 'gate.off(asleep, [this] { stopCard(); }, [] {});' 'stopCard();'
done
try QUALCOMM $W '		undo();' ''            # (the other two never get through a start here: nothing to undo)
for m in "INTEL $I" "MEDIATEK $M" "QUALCOMM $Q"; do
	try $m 'back.start(pci, [this] { return start(); })' 'start()'
done
[ $bad = 0 ] && echo "mutants_master: $n of $n caught"
exit $bad
