#!/bin/bash
# each rule of the driver taken out once; the made-up card must notice every time. After run.sh with the same O (its objects).
# ONLY=text runs those whose name has it, JOBS=n so many side by side. A mutant that only ends in a time-out is reported as such: then the test doesn't say why
LOW="nice -n ${NICE:-39}"; [ -z "$NICE" ] && command -v chrt >/dev/null && LOW="$LOW chrt -b 0"
cd "$(dirname "$0")/../.." || exit 1
O=${O:?the directory run.sh used}; M=$O/mutant; mkdir -p "$M"; n=0; WHICH=$ONLY; unset ONLY
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer -include src/dvm/dvm_names.h -Isrc/rtw89/include -Isrc -Isrc/ath9k -Isrc/crypto -Isrc/dvm -Itest/dvm"
S=src/dvm/dvm_drv.c
one() {		# NUMBER, WHAT, the text, what it becomes
	local m=$M/$1 b o rc; mkdir -p "$m"; b=$(basename $S); o=${b%.c}.o
	F_=$3 T_=$4 perl -0777 -pe '$f = $ENV{F_}; $n = () = /\Q$f\E/g; die if $n != 1; s/\Q$f\E/$ENV{T_}/' $S > "$m/$b" 2>/dev/null || { echo "BAD: '$3' is not once in $S"; return; }
	if [ $b = dvm_sta.c ]; then		# the test takes it in with an #include
		o=test_card.o; sed "s|\"[^\"]*dvm_sta.c\"|\"$m/$b\"|" test/dvm/test_card.c > "$m/test_card.c"; b=test_card.c
	fi
	nice -n 39 clang $F -c "$m/$b" -o "$m/new.o" 2> "$m/log" &&
	nice -n 39 clang -fsanitize=address,undefined "$m/new.o" $(ls "$O"/card/*.o | grep -v "/$o\$") -lpthread -o "$m/t" 2>> "$m/log" || { echo "BAD: does not build: $2"; return; }
	MADE=$m CARDS=1 QUICK=1 ASAN_OPTIONS=detect_leaks=0 GLIBC_TUNABLES=glibc.malloc.perturb=165 timeout ${T:-900} $LOW "$m/t" > "$m/log" 2>&1; rc=$?
	if [ $rc = 0 ]; then echo "BAD: NOT caught: $2"
	elif grep -q 'FAIL\|^card:\|Sanitizer\|runtime error' "$m/log"; then echo "caught: $2: $(grep -m1 'FAIL\|^card:\|Sanitizer\|runtime error' "$m/log" | cut -c1-110)"
	else echo "BAD: ended with $rc, without a word: $2"; fi
}
try() {
	case $1 in *"$WHICH"*) ;; *) return ;; esac
	n=$((n + 1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do wait -n; done
	one $n "$@" > "$M/$n.out" &
}
rm -f "$M/0.out"
one 0 'nothing taken out' '/* ---- the cards ---- */' '' > "$M/0.out"; grep -q 'NOT caught' "$M/0.out" || { echo "the driver as it is doesn't pass, no mutant says anything: $(cat "$M/0.out")"; exit 1; }
S=src/dvm/dvm_hw.c
try 'handled receive buffers keep their contents' 'dvm_rx_empty(sc, i);	/* all of it is done */' ''
try 'an odd answer of the inner bus is written back' '!= 0xffffffff && v == last' '!= 1'
try 'only the first packet of a receive buffer is read' 'at += (4 + len + DVM_RX_ALIGN - 1) & ~(DVM_RX_ALIGN - 1);' 'break;'
try 'only the first head of a receive buffer is cleared' 'at < IWN_RBUF_SIZE; at += DVM_RX_ALIGN' 'at < 4; at += DVM_RX_ALIGN'
wait
S=src/dvm/dvm_drv.c
try 'a session starts before older frames are out' 'i < DRAIN_MS && A->up && (t->out ||' 'false && (t->out ||'
try 'a hole is never told to the access point' "A->t[qid - sc->first_agg_txq].bar = true;	/*" ';	/*'
try 'a damaged frame is handed on' '(flags & IWN_RX_NOERROR) != IWN_RX_NOERROR || ' ''
try 'a frame for all is handed on unchecked' ' && dvm_ccmp_open(A->many[d[hl + 3] >> 6], s->data, len))' ')'
try 'a frame under a wrong key is handed on' '(flags & (IWN_RX_MPDU_DEC | IWN_RX_MPDU_MIC_OK)) == (IWN_RX_MPDU_DEC | IWN_RX_MPDU_MIC_OK)' 'true'
try 'a command that is never answered is not noticed' 'ms_since(A->cmd_ns) >= 2000' 'false'
try 'a queue that stands still is not noticed' 'ms_since(A->moved_ns[q]) < STUCK_MS' 'true'
try 'frames before a lost report stay' 'while (sc->txq[qid].read != idx) {' 'while (false) {'
# (not here, since nothing outside can tell: may_go() stands behind the station's own check of the key; that a card is gone is seen in tick() and in dvm_look();
# waiting frames are dropped in halt() and again when the station is given up; the place in the ring of commands counts only with several under way for two seconds)
try 'firmware that stopped is not noticed' '	if (sc->fatal)
		return fault("the firmware has stopped");' ''
try 'a card too hot goes on' '	if (sc->too_hot) {' '	if (false) {'
try 'the rest of a hot card never ends' 'if (ms_since(faults.hot_ns) >= HOT_MS)' 'if (false)'
try 'a hot card gets no rest' 'if (faults.hot_ns && ms_since(faults.hot_ns) < HOT_MS) {' 'if (false) {'
try 'a chip that reports faults without an end is set up for ever' 'if (faults.n > FAULTS && ' 'if (false && '
try 'bus mastering stays on' '	if (A->mastered)
		rtw_os_bus_master(A->pdev->os, false);
	A->mastered = false;
}' '}'
try 'the list of rates ends with 802.11n, not with the network'"'"'s lowest rate' '		rate_code(&basic, &t->e[n].plcp, &t->e[n].rflags);
		t->e[n].series = 0xff;' '		t->e[n] = t->e[n - 1];
		t->e[n].series = 0xff;'
try 'the lowest rate is 1 Mbit/s on 5 GHz too' 'return A->sta ? A->rates.basic : five(A->home.freq) ? six : one;' 'return one;'
S=src/dvm/dvm_sta.c
try 'the driver keeps the queues of a station that is gone' '#define rtw_given_up(hw, sta) dvm_given_up(hw)' '#define rtw_given_up(hw, sta) ((void)0)'
wait
for i in $(seq $n); do cat "$M/$i.out"; done
c=$(for i in $(seq $n); do cat "$M/$i.out"; done | grep -c '^caught')
echo "dvm mutants: $c of $n caught"
[ "$c" = "$n" ]
