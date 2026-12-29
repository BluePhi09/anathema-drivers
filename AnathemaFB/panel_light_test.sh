#!/bin/bash
# panel_light.cpp on a register block, then once per line of the list below with that mistake in it: each must be noticed
set -e
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -r "$T"' EXIT
go() {   # the source in $T/panel_light.inc
	${CXX:-c++} -std=gnu++17 -Wall -Wextra -Wno-unused-parameter -Wno-inconsistent-missing-override -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I"$T" -I. panel_light_test.cpp -o "$T/t" && "$T/t"
}
sed '/^#include/d; /^typedef .*IOPMDriver/d' panel_light.cpp > "$T/real"; cp "$T/real" "$T/panel_light.inc"
go
n=0 missed=0
while IFS= read -r m; do
	[ -n "$m" ] || continue
	python3 -I - "$m" "$T/real" "$T/panel_light.inc" <<'P'
import sys
a, b = sys.argv[1].split(' =>', 1); b = b.strip(); s = open(sys.argv[2]).read().replace('\n\t\telse switch', '\telse switch').replace('\n\tl = nullptr;', '\tl = nullptr;')
if a not in s: sys.exit('no longer in the source: ' + a)
open(sys.argv[3], 'w').write(s.replace(a, b, 1))
P
	n=$((n + 1))
	if go > "$T/log" 2>&1; then echo "NOT NOTICED: $m"; missed=1; elif grep -q ' error: ' "$T/log"; then echo "DOES NOT COMPILE: $m"; missed=1; elif [ "${VERBOSE:-}" ]; then echo "$m   | $(grep -m1 . "$T/log")"; fi
done <<'M'
!wanted ||  =>
h->trans != 3 || => false ||
|| h->pci->getBusNumber() =>
if (!bus) return nullptr; => if (!bus) bus = new IOPCIBridge;
31u << 11 => 30u << 11
!(l->lock = IOLockAlloc()) => ((l->lock = IOLockAlloc()), false)
if (!l->attach(on)) { l->release(); return nullptr; } => if (!l->attach(on)) return nullptr;
if (lock) IOLockFree(lock); =>
if (!name || strcmp(name, kPanelLightCall)) => if (!name)
if (!open) r = kIOReturnNotAttached;	else switch => switch
if (!taken) break; =>
lit = level != kPanelLightOff; => lit = true;
if (lit) pwm.level => pwm.level
level > PanelPWM::LEVELS ? (uint32_t)PanelPWM::LEVELS : level => level
pwm.show(lit) ? kIOReturnSuccess : kIOReturnNotResponding => (pwm.show(lit), kIOReturnSuccess)
if (!out) { r = kIOReturnBadArgument; break; } => if (!out) break;
if (!pwm.look(out, &others)) { r = kIOReturnNotResponding; break; } => pwm.look(out, &others);
if (others && lit) pwm.level = *out; =>
if (open && taken) { lit = true; => if (open) { lit = true;
if (open && taken) { lit = true; => if (taken) { lit = true;
{ lit = true; if => { if
if (open) pwm.giveBack(); =>
open = false; =>
l->close(); =>
l->terminate(kIOServiceRequired | kIOServiceSynchronous); =>
	l->release();	l = nullptr; => 	l = nullptr;
M
[ $missed = 0 ] || exit 1
echo "panel_light: $n mistakes, all noticed"
