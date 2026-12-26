#!/bin/bash
# each rule of ours taken out once; the made-up card must notice every time, and say why. After run.sh with the same O (its objects in san/).
# ONLY=text runs those whose name has it
cd "$(dirname "$0")/../.." || exit 1
O=${O:?the directory run.sh used}; m=$O/mutant; mkdir -p "$m"; bad=0; n=0
exec 8> "$O/lock"; flock -n 8 || { echo "ath10k: $O is in use"; exit 1; }
B="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer"
D="-include src/ath10k/ath10k_80211.h -Isrc/ath10k/include -Isrc/rtw89/include -Isrc/ath10k/athk/ath10k"
K=src/ath10k/athk/ath10k
try() {		# WHAT, the CASE that shows it, FILE, the text, what it becomes
	case $1 in *"$ONLY"*) ;; *) return ;; esac
	local b x=; b=$(basename "$3" .c); [ "$b" != ath10k_mac ] || x=-DATH10K_EXTRA_C
	F=$4 T=$5 perl -0777 -pe '$f = $ENV{F}; $n = () = /\Q$f\E/g; die if $n != 1; s/\Q$f\E/$ENV{T}/' "$3" > "$m/$b.c" 2>/dev/null || { echo "mutants: '$4' is not once in $3"; bad=1; return; }
	n=$((n + 1))
	nice -n 39 clang $B $D $x -I"$(dirname "$3")" -c "$m/$b.c" -o "$m/new.o" &&
	nice -n 39 clang -fsanitize=address,undefined "$m/new.o" $(ls "$O"/san/*.o | grep -v "/$b\.o\$") -lpthread -o "$m/t" || { echo "does not build: $1"; bad=1; return; }
	CARD=6174 CASE=$2 ATH10K_FW="$O/fw" ASAN_OPTIONS=detect_leaks=0 GLIBC_TUNABLES=glibc.malloc.perturb=165 timeout "${LIMIT:-100}" "$m/t" > "$m/log" 2>&1; local rc=$?
	if [ $rc = 0 ]; then echo "NOT caught: $1"; bad=1
	elif grep -q '^FAIL\|^card:\|Sanitizer\|runtime error' "$m/log"; then echo "caught: $1: $(grep -m1 '^FAIL\|^card:\|Sanitizer\|runtime error' "$m/log" | cut -c1-110)"
	else echo "ended with $rc, without a word: $1"; bad=1; fi
}
all() {		# a function, so that the shell has read all of it before the first one runs
try 'the upload from memory the card cannot reach' base $K/pci.c 'treq = skb_put_data(qskb, req, req_len);' 'treq = req;'
try 'no elements in the probe requests' base $K/mac.c 'if (!hw_req->ies.ies[i] ||' 'if (true ||'
try 'the queue is not on the schedule' base src/ath10k/ath10k_mac.c '	ieee80211_schedule_txq(hw, q);' ''
try 'packet numbers taken away' base $K/htt_rx.c '			ath10k_htt_rx_h_mpdu(ar, &amsdu, status, true, NULL,
					     NULL, peer_id, frag);' '			ath10k_htt_rx_h_mpdu(ar, &amsdu, status, false, NULL,
					     NULL, peer_id, frag);'
try 'nothing for the station to trim' base src/ath10k/ath10k_mac.c '	if (!add_tail(s)) {' '	if (false) {'
try 'a part addressed to us in a group frame' base src/ath10k/ath10k_mac.c "if (!(h->addr1[0] & 1) && iv[3] >> 6) {" 'if (false) {'
try 'an A-MSDU without its first part' base $K/htt_rx.c '	if (!is_first)
		return false;' ''
try 'parts are not marked as an A-MSDU' base src/ath10k/ath10k_mac.c 'out->data[24] |= 0x80;' ''
try 'a missed beacon is not reported' base $K/mac.c '	ieee80211_beacon_loss(vif);' ''
try 'only one report of a router gone' base $K/mac.c '	ieee80211_connection_loss(vif);' ''
try 'a silent firmware is not asked' hung src/ath10k/ath10k_card.c '			ath10k_wmi_echo(ar, ECHO_ID);' ''
try 'a lost interrupt stays lost' mute src/ath10k/ath10k_card.c '			napi_schedule(&ar->napi);' '			;'
try 'commands into a card that is down' crash $K/htc.c ' || htc->ar->state == ATH10K_STATE_RESTARTING' ''
try 'the bus stays on when it stops' base $K/pci.c '	ath10k_pci_bus(ar, false);	/* ANX: before its memory goes */' ''
try 'the bus on before the rings are in' base $K/pci.c '	ath10k_pci_retry_off(ar_pci->pdev);
	ret = ath10k_pci_force_wake(ar);' '	ath10k_pci_bus(ar, true);
	ret = ath10k_pci_force_wake(ar);'
try 'the machine'"'"'s own board data is not looked for' variant $K/core.c 'if (hdr->type != ATH10K_SMBIOS_BDF_EXT_TYPE)' 'if (true)'
try 'a second crash goes unnoticed' again $K/mac.c '{
	atomic_set(&ar->pending_recovery, 0);' '{'
try 'a lost station is still pointed at' again src/ath10k/ath10k_mac.c 'void ath10k_station_lost(void)
{
	M.sta = NULL;' 'void ath10k_station_lost(void)
{'
}
all
echo "$n mutants$([ $bad = 0 ] && echo ', all caught')"
exit $bad
