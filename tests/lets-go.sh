#!/bin/bash
# Every driver that holds its device open must close it while the device goes away (willTerminate, didTerminate or
# message), not only in stop(): IOKit calls stop() only once the device is closed, so a driver that waits for it stays
# for ever after its card or adapter was pulled out, and the slot or USB port stays busy.
cd "$(dirname "$0")/.." || exit 1
bad=0 n=0
body() { awk -v fn="[ *:]($1)[(]" '{ sub(/\/\/.*/, "") } !on && $0 ~ fn && (/\{/ || !/;[ \t]*$/) && !/^(\t\t|     )|^[ \t]*(if|for|while|return|else|switch)/ { on = 1; if (/\}[ \t]*$/) { print; on = 0; next } } on { print } on && /^( {4}|\t)?\}/ { on = 0 }' "$2"; }
while IFS= read -r f; do
	n=$((n + 1))
	# one that only looks at the device in probe(), and closes it there, holds nothing afterwards (AnathemaDriveGuard)
	awk '/[ *]probe\(/ { on = 1 } !on { print } on && /^( {4}|\t)?\}/ { on = 0 }' "$f" | grep -q -e '->open(this' ||
		{ awk '/[ *]probe\(/ { on = 1 } on { print } on && /^( {4}|\t)?\}/ { on = 0 }' "$f" | grep -q 'close(this)' ||
			{ echo "$f: probe() opens its device and never closes it"; bad=1; }; continue; }
	# AnathemaDriveGuard opens the drive in look(), a helper of probe(): it reads the drive's mark, closes it, and probe() then says no, so nothing
	# of it stays on the drive and IOKit never calls didTerminate(). That stays true only while probe() alone calls look() and look() closes on every way out.
	if [ "$f" = AnathemaDriveGuard/AnathemaDriveGuard.cpp ]; then
		look=$(body look "$f")
		[ "$(grep -c -e '->open(this' "$f")" = 1 ] && grep -q -e '->open(this' <<< "$look" &&
			[ "$(grep -cE '\blook\(' "$f")" = 2 ] && body probe "$f" | grep -qE '\blook\(' &&
			awk '/->open\(this/ { o = 1; next } /close\(this\)/ { c = o; exit } o && /return/ && !/if \(!open\) return|\[\]\(/ { exit } END { exit !c }' <<< "$look" ||
			{ echo "$f: look() doesn't close the drive on every way out, or not only probe() calls it"; bad=1; }
		continue
	fi
	# the functions that IOKit calls then, up to the closing brace, or a helper of ours that they call; not stop() and free(), which come too late
	gone=$(body 'didTerminate|willTerminate|shutDownGated' "$f")
	helpers=$(grep -oE '\b[A-Za-z_]+\(' <<< "$gone" | tr -d '(' | sort -u | grep -vxE 'didTerminate|willTerminate|stop|free|start|probe|close|if|for|while|switch|return' | paste -sd '|')
	{ echo "$gone"; [ -z "$helpers" ] || body "$helpers" "$f"; } | grep -q 'close(this)' ||
		{ echo "$f: closes its device only in stop()"; bad=1; }
done < <(grep -rlE --include='*.cpp' -e '->open\(this' Anathema*/)
# Unloaded by hand, a card on bus 0 is found again only if detach() asks for the reset macOS has marked (shared/pci_again.h)
for d in RE RGE IGC EM GbE ALC AQ BGE MSK VMX I2CHID; do
	grep -A3 'void detach(IOService \*provider) override' "Anathema$d/Anathema$d.cpp" | grep -q 'anaPCIAgain(this, provider)' ||
		{ echo "Anathema$d: every second load by hand finds no card on bus 0"; bad=1; }
done
for f in AnathemaWiFi/AnathemaWiFi.cpp AnxWiFi80211/src/AnxWiFiController.cpp; do		# Wi-Fi inside the processor's chipset is on bus 0
	grep -A4 -E '(void|::)[ ]?detach\(IOService \*provider\)|void AnxWiFiBus::detach' "$f" | grep -q 'anaPCIAgain(this, provider)' ||
		{ echo "$f: every second load by hand finds no card on bus 0"; bad=1; }
done
[ "$n" -gt 0 ] || { echo "no driver found"; exit 1; }
[ "$bad" = 0 ] && echo "$n drivers let go of a device that is gone"
exit $bad
