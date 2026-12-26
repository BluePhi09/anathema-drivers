#!/bin/bash
# Every driver that holds its device open must close it while the device goes away (willTerminate, didTerminate or
# message), not only in stop(): IOKit calls stop() only once the device is closed, so a driver that waits for it stays
# for ever after its card or adapter was pulled out, and the slot or USB port stays busy.
cd "$(dirname "$0")/.." || exit 1
bad=0 n=0
# the functions of these names (a|b), each up to its closing brace; the opening one may stand on the next line
func() {
	awk -v names="(^|[^A-Za-z_])($1)[(]" '!on && $0 ~ names && !/;/ { on = 1 } on { print } on && /^( {4}|\t)?\}/ { on = 0 }' "$2"
}
while IFS= read -r f; do
	n=$((n + 1))
	# one that only looks at the device in probe(), and closes it there, holds nothing afterwards (AnathemaDriveGuard)
	awk '/[ *]probe\(/ { on = 1 } !on { print } on && /^( {4}|\t)?\}/ { on = 0 }' "$f" | grep -q -e '->open(this' ||
		{ awk '/[ *]probe\(/ { on = 1 } on { print } on && /^( {4}|\t)?\}/ { on = 0 }' "$f" | grep -q 'close(this)' ||
			{ echo "$f: probe() opens its device and never closes it"; bad=1; }; continue; }
	# the function that IOKit calls then, up to its closing brace, or a helper of ours that it names
	body=$(func 'didTerminate|willTerminate|shutDownGated' "$f")
	helper=$(grep -oE '\b[A-Za-z_]+\(\);' <<<"$body" | tr -d '();' | sort -u | paste -sd'|')
	{ echo "$body"; [ -z "$helper" ] || func "$helper" "$f"; } | grep -q 'close(this)' ||
		{ echo "$f: closes its device only in stop()"; bad=1; }
done < <(grep -rlE --include='*.cpp' -e '->open\(this' Anathema*/)
[ "$n" -gt 0 ] || { echo "no driver found"; exit 1; }
[ "$bad" = 0 ] && echo "$n drivers let go of a device that is gone"
exit $bad
