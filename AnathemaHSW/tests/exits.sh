#!/bin/bash
# exits.sh PROGRAM [sim]: ends hgt_vfio in every way with an endless job on the engine and reads in the register log what it did last.
# Without sim: on the real chip, as root. Then a new run after each end shows whether the chip is usable again.
P=$1; SIM=$2; T=$(mktemp -d); PORT=${PORT:-47199}; bad=0
python3 -I "$(dirname "$0")/reglog.py" 127.0.0.1 $PORT "$T/reg" & L=$!
trap 'kill $L; rm "$T/reg" "$T/out"; rmdir "$T"' EXIT
sleep 0.5
for s in TERM INT HUP QUIT PIPE SEGV BUS ABRT KILL; do
	: > "$T/reg"
	{ $P $SIM log=127.0.0.1:$PORT busy die $(kill -l $s) sleep 1; } > "$T/out" 2>&1; rc=$?
	# the last things written: ring off, engine reset, bus master off, forcewake released
	w=$(cut -d' ' -f3- "$T/reg" | grep -nE '^(w 203c 0|w 941c 2|bus master off|w a188 10000|end)$' | tail -7 | cut -d: -f2 | tr '\n' ';')
	case $w in *"w 203c 0;"*"w 941c 2;"*"bus master off;"*end\;) how=clean;; *) how=left;; esac
	[ $s = KILL ] && want=left || want=clean
	echo "$s: exit $rc, $how ($w)"; [ $how = $want ] || bad=1
	$P $SIM store > "$T/out" 2>&1 || { bad=1; echo "  the next run fails:"; tail -3 "$T/out"; }
done
[ $bad = 0 ] && echo "exits: all as wanted" || echo "exits: FAILED"
exit $bad
