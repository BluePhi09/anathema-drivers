#!/bin/bash
# each rule of ours taken out once; the made-up card must notice every time, and say why. After run.sh with the same O (its objects in san/).
# ONLY=text runs those whose name has it
LOW="nice -n 39"; command -v chrt >/dev/null && LOW="$LOW chrt -b 0"	# right in front of the program: whoever starts this may have a priority of its own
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
	if [ "$b" = rtw89_sta ]; then			# the station is part of test_card.c: the same three files side by side, one of them changed
		mkdir -p "$m/src/rtw89" "$m/src/ath10k" "$m/test/ath10k" && mv "$m/$b.c" "$m/src/rtw89/" && cp src/ath10k/ath10k_sta.c "$m/src/ath10k/" &&
		cp test/ath10k/test_card.c "$m/test/ath10k/" && b=test_card && N="-Isrc/rtw89/include -include src/ath10k/ath10k_names.h -Isrc/rtw89 -Isrc/ath10k -Itest/ath10k -Itest/rtw89" &&
		nice -n 39 clang $B $N -c "$m/test/ath10k/test_card.c" -o "$m/new.o"
	else nice -n 39 clang $B $D $x -I"$(dirname "$3")" -c "$m/$b.c" -o "$m/new.o"; fi &&
	nice -n 39 clang -fsanitize=address,undefined "$m/new.o" $(ls "$O"/san/*.o | grep -v "/$b\.o\$") -lpthread -o "$m/t" || { echo "does not build: $1"; bad=1; return; }
	CARD=6174 CASE=$2 ATH10K_FW="$O/fw" ASAN_OPTIONS=detect_leaks=0 GLIBC_TUNABLES=glibc.malloc.perturb=165 timeout "$([ $2 = goes ] && echo 900 || echo "${LIMIT:-100}")" $LOW "$m/t" > "$m/log" 2>&1; local rc=$?
	if [ $rc = 0 ]; then echo "NOT caught: $1"; bad=1
	elif [ $rc = 142 ]; then echo "caught: $1: no end"
	elif grep -q '^FAIL\|^card:\|Sanitizer\|runtime error\|fit behind' "$m/log"; then echo "caught: $1: $(grep -m1 '^FAIL\|^card:\|Sanitizer\|runtime error\|fit behind' "$m/log" | cut -c1-110)"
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
try 'a part addressed to us in a group frame' odd src/ath10k/ath10k_mac.c "if (!(h->addr1[0] & 1) && iv[3] >> 6) {" 'if (false) {'
try 'an A-MSDU without its first part' base $K/htt_rx.c '	if (!is_first)
		return false;' ''
try 'parts are not marked as an A-MSDU' base src/ath10k/ath10k_mac.c 'out->data[24] |= 0x80;' ''
try 'a missed beacon is not reported' base $K/mac.c '	ieee80211_beacon_loss(vif);' ''
try 'only one report of a router gone' base $K/mac.c '	ieee80211_connection_loss(vif);' ''
try 'a silent firmware is not asked' hung src/ath10k/ath10k_card.c '			ath10k_wmi_echo(ar, ECHO_ID);' ''
try 'a lost interrupt stays lost' mute src/ath10k/ath10k_card.c '			napi_schedule(&ar->napi);' '			;'
try 'commands into a card that is down' crash $K/htc.c ' || htc->ar->state == ATH10K_STATE_RESTARTING' ''
try 'the bus stays on when it stops' base $K/pci.c '	ath10k_pci_bus(ar, false);	/* ANX: before its memory goes */' ''
try 'the rings are filled again while the card is reset' refill $K/pci.c '	ath10k_pci_rx_retry_sync(ar);

	/* Most likely' '	/* Most likely'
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
try 'a frame longer than its buffer' odd $K/htt_rx.c 'if (len <= (u32)ath10k_htt_rx_msdu_size(&ar->hw_params))' 'if (true)'
try 'a frame as long as our buffer, not the card'"'"'s' odd $K/htt_rx.c 'if (len <= (u32)ath10k_htt_rx_msdu_size(&ar->hw_params))' 'if (len <= 3700)'
try 'a frame shorter than its header' odd $K/htt_rx.c 'if (msdu->len < need) {' 'if (false) {'
try 'an offloaded frame longer than its buffer' odd $K/htt_rx.c 'if (__le16_to_cpu(rx->msdu_len) > HTT_RX_BUF_SIZE - sizeof(*rx)) {' 'if (skb_tailroom(msdu) < __le16_to_cpu(rx->msdu_len)) {'
try 'an address of nobody goes unnoticed' stray src/ath10k/ath10k_card.c 'if (ar->state == ATH10K_STATE_ON && ar->htt.rx_confused) {' 'if (false) {'
try 'an unfinished frame goes unnoticed' undone src/ath10k/ath10k_card.c 'if (ar->state == ATH10K_STATE_ON && ar->htt.rx_confused) {' 'if (false) {'
try 'LLC taken for a packet number' odd src/ath10k/ath10k_mac.c '!(iv[3] & 0x20) || ' ''
try 'the station itself takes a group key for us alone' odd src/rtw89/rtw89_sta.c 'if (!(h->addr1[0] & 1) && iv[3] >> 6) {' 'if (false) {'
try 'an A-MSDU with another key number' odd src/ath10k/ath10k_mac.c 'if (prot && first->data[hl + 3] >> 6)' 'if (false)'
try 'a fragment without an address' odd $K/htt_rx.c '		if (htt->rx_ring.in_ord_rx) {
			ath10k_htt_rx_odd(' '		if (false) {
			ath10k_htt_rx_odd('
try 'received frames without addresses' odd $K/htt_rx.c '		if (htt->rx_ring.in_ord_rx) {	/* ANX' '		if (false) {	/* ANX'
try 'more sent frames than the report holds' odd $K/htt_rx.c 'if (msdu_count > room) {' 'if (false) {'
try 'statistics of more sendings than there is room for' odd $K/htt_rx.c 'if (tx_stats->tx_ppdu_cnt > PEER_STATS_FOR_NO_OF_PPDUS) {' 'if (false) {'
try 'statistics shorter than they are' odd $K/htt_rx.c 'if (len < sizeof(*hdr) + ATH10K_10_2_TX_STATS_OFFSET + sizeof(*tx_stats)) {' 'if (false) {'
try 'packets back while the boot loader has them' nobmi $K/pci.c '		ath10k_pci_bus(ar, false);
		ath10k_ce_cancel_send_next(' '		ath10k_ce_cancel_send_next('
# ("only ones is no crash of the firmware" can't be seen alone: the poll looks for a card that is gone first, and the dump is waited for before the queues go)
try 'a card that is gone is asked for ever' goes $K/pci.c '	if (ath10k_pci_has_device_gone(ar)) {	/* ANX: "every' '	if (false) {	/* ANX: "every'
try 'it has sent what it was never given' ahead $K/ce.c '		if (CE_RING_DELTA(nentries_mask, sw_index, read_index) >
		    CE_RING_DELTA(nentries_mask, sw_index, src_ring->write_index))' '		if (false)'
try 'the second try for a buffer comes in the middle of the reset' nomem $K/pci.c '	ath10k_pci_rx_retry_sync(ar);

	cancel_work_sync(&ar_pci->dump_work);' '	cancel_work_sync(&ar_pci->dump_work);'
try 'memory for the firmware, as much as it says' wants $K/wmi.c 'num_units > ATH10K_WMI_CHUNK_MAX / round_up(unit_len, 4)' 'false'
try 'memory for the firmware in pieces of any size' wants $K/wmi.c '!unit_len || unit_len > ATH10K_WMI_CHUNK_MAX ||' '!unit_len ||'
try 'memory for the firmware in pieces of nothing' wants $K/wmi.c '!unit_len || unit_len >' 'unit_len >'
try 'more requests for memory than there are' wants $K/wmi.c '		if (!arg.mem_reqs[i]) {' '		if (false) {'
}
all
echo "$n mutants$([ $bad = 0 ] && echo ', all caught')"
exit $bad
