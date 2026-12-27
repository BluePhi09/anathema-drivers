#!/bin/bash
# nomem_qwx.sh: test/host/test_nomem_qwx.c on the driver as it is, then with each check of a refused request taken out once: it must
# notice every time. From run.sh: NOINC (the folder with the empty libkern.h). QUICK=1: without the second part
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
F="-std=gnu11 -O1 -w -g -fsanitize=address,undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections -I$NOINC -I$t/src/qwx"
clang $F -include stdbool.h -include limits.h -include stdlib.h '-Dmemset_s(p,n,v,m)=memset(p,v,m)' -Dsnprintf=__builtin_snprintf -c "$t/src/qwx/qwx_xnu.c" -o "$t/x.o" || exit 1
run() {         # stop at the first failure? names in its report?
	clang $F "$t/test/host/test_nomem_qwx.c" "$t/x.o" -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/m" || exit 1
	env ${1:+ONE=1} ASAN_OPTIONS=detect_leaks=0:symbolize=${2:-1} timeout 900 "$t/m" > "$t/out" 2>&1
}
run; rc=$?; grep '^FAIL\|^test_nomem' "$t/out"; [ $rc != 124 ] || echo "nomem_qwx: not over after 900 s: no result"; [ $rc = 0 ] || { grep -m1 -A6 'ERROR: Addr' "$t/out"; exit 1; }
[ -z "$QUICK" ] || exit 0
Q=src/qwx/qwx.c; bad=0; n=0
try() {         # WHAT, the text, what it becomes
	F1=$2 T=$3 perl -0pe '$f = quotemeta $ENV{F1}; s/$f/$ENV{T}/' "$Q" > "$t/$Q"
	cmp -s "$Q" "$t/$Q" && { echo "nomem_qwx: '$2' is not in $Q"; bad=1; return; }
	n=$((n + 1)); run 1 0; rc=$?; grep -q '^FAIL' "$t/out" && return
	bad=1; [ $rc = 124 ] && echo "no result, not over after 900 s: $1" || echo "NOT caught: $1"
}
try 'send places' 'if (tx_ring->data == NULL)
		return ENOMEM;' ''
try 'send reports' 'if (dp->tx_ring[i].tx_status == NULL) {' 'if (0) {'
try 'receive places' 'if (rx_ring->rx_data == NULL)
		return ENOMEM;' ''
try 'a pipe to the card' 'if (txdata == NULL)' 'if (0)'
try 'a pipe from the card' 'if (rxdata == NULL)' 'if (0)'
try 'a pipe'"'"'s ring' 'if (ce_ring == NULL)' 'if (0)'
try 'places given back, named still, sending' 'pipe->src_ring->per_transfer_context[j] = NULL;' ''
try 'places given back, named still, receiving' 'pipe->dest_ring->per_transfer_context[j] = NULL;' ''
try 'arrays of the pipes to the card left behind' 'pipe->src_ring && pipe->src_ring->per_transfer_context[0]' '0'
try 'arrays of the pipes from the card left behind' 'pipe->dest_ring && pipe->dest_ring->per_transfer_context[0]' '0'
try 'no refill without a whole packet' '	/* (no whole packet among them' '	if (!total_msdu_reaped) return 0;
	/* (no whole packet among them'
try 'pieces without an end left behind' 'if (purge || !total_msdu_reaped) {
			while (' 'if (purge || !total_msdu_reaped) {
			while (purge && '
try 'places without memory forgotten' 'rx_ring->missing = num_remain;' ''
try 'missing places never asked for again' 'req_entries + rx_ring->missing' 'req_entries'
try 'a ring timer that is stopped never starts again' '	update_timer->started = 0;
}' '}'
try 'memory for the firmware, as much as it says' 'le32toh(ind->mem_seg[i].size) > QWX_FWMEM_MAX - total_size' '0'
echo "nomem_qwx: $n tried, bad=$bad"
exit $bad
