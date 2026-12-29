#!/bin/bash
# mutants_work.sh: each rule that keeps a work from outliving the driver's memory taken out once, and the one that keeps the card from going deaf; test_pci must notice every time.
# Called by run.sh: O and OBJ, its objects, CARD, RTW89_FW
cd "$(dirname "$0")/../.." || exit 1
. test/judge.sh
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; d=$r/AnathemaWiFi; bad=0; n=0
mkdir -p "$d/test"; cp -r ../shared "$r/"; cp -r include src "$d/"; cp -r test/rtw89 test/host "$d/test/"
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -I$d/src/rtw89/include"
try() {         # FILE, WHAT, the text, what it becomes
	local objs w seen=
	grep -qF -- "$3" "$1" || { echo "mutants_work: '$3' is not in $1"; bad=1; return; }
	F=$3 T=$4 perl -0pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } s/\Q$f\E/$t/' "$1" > "$d/$1"
	n=$((n + 1)); objs=$OBJ
	case $1 in *rtw89_sta.c) ;; *)
		nice -n 39 clang $F -c "$d/$1" -o "$d/x.o" || { echo "does not build: $2"; bad=1; }
		objs="${OBJ/"$O/$(basename "$1" .c).o"/} $d/x.o" ;;
	esac
	nice -n 39 clang $F -DCARD_$CARD -c "$d/test/rtw89/test_pci.c" -o "$d/t.o" &&
	nice -n 39 clang -fsanitize=address,undefined $objs "$d/t.o" -lpthread -o "$d/m" || { echo "does not build: $2"; bad=1; }
	for w in 1 2 3; do
		WORKS=$w ASAN_OPTIONS=detect_leaks=0 judge "$2, part $w" "$d/log" 200 "$d/m" > "$d/said" && { seen="part $w: $SEEN"; break; }
		grep "NO RESULT" "$d/said" && { bad=1; break; }
	done
	if [ -n "$seen" ]; then echo "  caught: $2, $seen"; elif ! grep -q "NO RESULT" "$d/said"; then echo "NOT caught: $2"; bad=1; fi
	cp "$1" "$d/$1"
}
S=src/rtw89/rtw89_sta.c; C=src/rtw89/linux/core.c; L=src/rtw89/rtw89_lnx.c
# nothing taken out: it must pass, or whatever fails below proves nothing
try $C 'nothing' 'static void rtw89_core_txq_work' 'static void rtw89_core_txq_work' > "$r/control"
grep -q '^NOT caught: nothing$' "$r/control" && n=0 bad=0 || { echo "mutants_work: the unchanged driver fails too"; cat "$r/control"; exit 1; }
try $C 'a stopped core still sends' $'	if (!test_bit(RTW89_FLAG_RUNNING, rtwdev->flags))\n		return;\n\n	for (ac = 0;' '	for (ac = 0;'
try $C 'the driver goes with its works queued' 'rtw_works_forget(rtwdev, sizeof(*rtwdev));' ''
try $S 'the interface goes with its works queued' 'rtw_works_forget(S.vif, sizeof *S.vif + (size_t)S.hw->vif_data_size);' ''
try $S 'our own works are wiped while queued' 'rtw_works_forget(&S, sizeof S);' ''
try $S 'a card that dies during the goodbye keeps the station' 'if (S.dead && !given)' 'if (false)'
try src/rtw89/linux/pci.c 'a look at the card fetches frames only if the card says there are any' 'if (likely(rtwpci->running)) {' 'if (likely(rtwpci->running) && (isrs.isrs[0] & 5)) {'
try $L 'only one of the two lists' 'for (int i = 0; i < 2; i++) {
		struct workq *q = &wq[i];
		list_for' 'for (int i = 0; i < 1; i++) {
		struct workq *q = &wq[i];
		list_for'
try $L 'a running work is not waited for' '(void)WAIT(&q->running, q->running != w, 0ULL);
			i = -1;' 'break;'
try $L 'what queued itself meanwhile stays' 'i = -1;				/* it may' '/* it may'
try $L 'nothing is forgotten at all' '(uintptr_t)w - (uintptr_t)mem < size' 'false'
[ $bad = 0 ] && echo "rtw89 mutants_work, $CARD: $n of $n caught"
exit $bad
