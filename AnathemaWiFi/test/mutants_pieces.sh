#!/bin/bash
# mutants_pieces.sh: mistakes in how the MediaTek driver takes its memory in pieces and finds a buffer in them;
# test/host/test_pieces must notice every one. From run.sh: OBJS (the C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
. test/judge.sh
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp; bad=0; n=0
build() { clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/mt76" "$t/test/host/test_pieces.cpp" $OBJS -o "$t/m"; }
# V=1 tells by what each was noticed
run() { ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > "$t/out" 2>&1; } 2> /dev/null
build && run || { echo "mutants_pieces: fails without a mutant"; exit 1; }
try() {         # WHAT, the text, what it becomes
	grep -qF -- "$2" $B || { echo "mutants_pieces: '$2' is not in $B"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $B > "$t/$B"
	n=$((n + 1))
	if ! build; then echo "does not build: $1"; bad=1
	elif ! ASAN_OPTIONS=detect_leaks=0 judge "$1" "$t/out" 300 "$t/m"; then bad=1
	elif [ -n "$V" ]; then echo "$1: $(grep -a -m1 kit: "$t/out")"; fi
}
try 'pieces of 16 KB' 'kPiece = 8192, kPieces = 128' 'kPiece = 16384, kPieces = 64'
try 'pieces of one page' 'kPiece = 8192, kPieces = 128' 'kPiece = 4096, kPieces = 256'
try 'a long ring in the shared block' 'allocDma(descPool, 8192)' 'allocDma(descPool, 65536)'
try 'the last piece is missing' 'i * per < n; i++)' '(i + 1) * per < n; i++)'
try 'the driver writes into the first buffer of a piece' '.va + i % (kPiece / size) * size' '.va'
try 'the card is told the first buffer of a piece' '.pa + i % (kPiece / size) * size' '.pa'
try 'the card is told another piece' '(uint32_t)piece[i / (kPiece / size)].pa' '(uint32_t)piece[0].pa'
try 'the firmware lies in another buffer' 'fwdlBufs.pa(fwdlCpu)' 'fwdlBufs.pa(0)'
try 'the command lies in another buffer' 'mcuBufs.pa(i)' 'mcuBufs.pa(0)'
try 'the frame lies in another buffer' 'tokenBufs.pa(t)' 'tokenBufs.pa(0)'
try 'a received packet is read elsewhere' 'handlePacket(r.bufs.va(i), len)' 'handlePacket(r.bufs.va(0), len)'
try 'a refused piece goes unnoticed' '!allocBufs(rx[i].bufs, rx[i].n, kRxBuf))' '(allocBufs(rx[i].bufs, rx[i].n, kRxBuf), false))'
try 'the receive buffers are never given back' 'freeBufs(r.bufs);' ''
try 'the long receive ring is never given back' 'freeDma(r.desc);' ''
try 'the send ring is never given back' 'freeDma(txDesc);' ''
[ $bad = 0 ] && echo "mutants_pieces: $n of $n caught"
exit $bad
