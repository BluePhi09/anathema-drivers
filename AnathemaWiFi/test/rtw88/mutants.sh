#!/bin/bash
# mutants.sh: each rule of ours in this backend taken out once; test_card must notice every time. After run.sh with the same O (its
# objects), F and RTW88_FW
cd "$(dirname "$0")/../.." || exit 1
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT; n=0
N="-include src/rtw88/rtw88_names.h -Isrc/rtw89/include"; Z="-include src/rtw88/rtw88_80211.h -Isrc/rtw88/include -Isrc/rtw89/include"
one() {         # DIRECTORY, FILE, WHAT, the text, what it becomes
	local d=$1 o f=$Z c=$2 e; o=$(basename "$2" .c)
	case $o in rtw88_mac) f="$Z -DRTW88_EXTRA_C";; rtw88_sta|rtw89_sta) f=$N o=test_card c=test/rtw88/test_card.c;; rtw88_linked.h) o=pci c=src/rtw88/linux/pci.c;; esac
	local with="-Wl,--wrap=ieee80211_stop_queue -lpthread" # ODDLY=part: test_odd instead of test_card
	grep -qF -- "$4" "$2" || { echo "rtw88 mutants: '$4' is not in $2"; return 1; }
	mkdir -p "$d/o"; cp -r src test "$d/"; cp -p "$O"/*.o "$d/o/"; [ -z "${ODDLY:-}" ] || { rm "$d/o/test_card.o"; cp -p "$O/odd/test_odd.o" "$d/o/"; with=$OL; }
	F=$4 T=$5 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' "$2" > "$d/$2"
	(cd "$d" && nice -n 39 clang $F $f -w -c "$c" -o "o/$o.o" && nice -n 39 clang -fsanitize=address,undefined o/*.o $with -o m) || { echo "does not build: $3"; return 1; }
	ODD=${ODDLY:-} CHIP=${CHIP_:-8821c} ASAN_OPTIONS=detect_leaks=0 timeout 200 "$d/m" > "$d/log" 2>&1; e=$?
	[ -z "${WHY:-}" ] || echo "$3: $(grep -m 1 "^FAIL\|ERROR: \|complains\|^card" "$d/log" || echo "rc $e, $(tail -1 "$d/log")")"
	[ $e != 0 ] || { echo "NOT caught: $3"; return 1; }
	[ $e != 124 ] || grep -q "^FAIL\|ERROR: " "$d/log" || { echo "hangs without a word: $3"; return 1; }
}
try() {
	n=$((n + 1)); while [ "$(jobs -rp | wc -l)" -ge "${J:-4}" ]; do sleep 0.2; done
	{ one "$r/$n" "$@" && touch "$r/$n.ok"; rm -rf "${r:?}/$n"; } &
}
C=src/rtw88/rtw88_card.c M=src/rtw88/rtw88_mac.c P=src/rtw88/linux/pci.c
try src/rtw89/rtw89_lnx.c 'an answer that a stand cut off is lost' 'if (now - end < STOOD_NS)' 'if (true)'
try src/rtw89/rtw89_lnx.c 'every wait is made twice' 'if (now - end < STOOD_NS)' 'if (false)'
try src/rtw89/rtw89_sta.c 'one look is enough for a silent firmware' 'now - S.silent_at >= NSEC_PER_SEC / 2' 'true'
try $P 'the bus before the rings are in' 'rtw_pci_reset_trx_ring(rtwdev);' 'rtw88_bus(rtwdev, true); rtw_pci_reset_trx_ring(rtwdev);'
try $P 'the bus stays on after a stop' 'rtw88_bus(rtwdev, false);	/* ANX: before its memory goes */' ''
try $P 'the bus goes only after the memory' 'rtw88_bus(rtwdev, false);	/* ANX: before its memory goes */' 'rtw_pci_dma_release(rtwdev, rtwpci); rtw88_bus(rtwdev, false);'
try src/rtw88/linux/main.c 'the bus stays on after a failed start' 'rtw88_bus(rtwdev, false);	/* ANX */' ''
try src/rtw88/linux/mac.c 'the fuse voltage goes off at the first start only' 'ret = rtw_efuse_ldo25_off(rtwdev);	/* ANX: at every start */' ''
try $P 'the look during a start eats the news of a frame' 'if (!rtwpci->running) {' 'if (false) {'
try $P 'a full ring is not looked at' '(IMR_ROK | IMR_RDU)' 'IMR_ROK'
try $P 'a card that is gone has frames without end' 'cur_wp >= ring->r.len' 'false'
try $C 'a card that is gone keeps the station' 'rtw88_given_up(hw);' ''
try src/rtw88/rtw88_sta.c 'a card given up keeps the station' 'rtw88_given_up(S.hw);' ''
try $C 'a dead firmware is never noticed' 'W.failed >= COMMANDS_MIN' 'false'
try $C 'a lost interrupt is never looked for' 'n = rtw_pci_look_at_rings(dev);' 'n = 0;'
try $C 'a busy card counts as idle' 'idle = rtw_pci_rings_sent(dev);' 'idle = true;'
try src/rtw89/rtw89_sta.c 'every frame has the same number' 'atomic64_inc_return(&key->tx_pn)' '1'
try $P 'a full ring is not reported' 'ieee80211_stop_queue(rtwdev->hw, skb_get_queue_mapping(skb));' ''
try $M 'a stopped queue never goes on' 'M.wake |= BIT(ac);' ''
T=src/rtw89/rtw89_sta.c
try $T 'nobody listens for the access point' '++S.ap.quiet >= (fw ? QUIET_FW : QUIET)' 'false'
CHIP_=8822c try $T 'a firmware that counts beacons is believed for ever' '(fw ? QUIET_FW : QUIET)' '(fw ? ~0u : QUIET)'
try $T 'not hearing it while scanning counts' '!S.scanning && ++S.ap.quiet' '++S.ap.quiet'
try $T 'what the access point sends is not heard' 'S.ap.heard = true;' ''
try $T 'a session begins with older frames on their way' '!older_out()' 'false'
try $T 'what the card has fetched counts as sent' '(!ieee80211_hw_check(S.hw, FETCHED_IS_DONE) || rtw_tx_idle(S.hw))' 'true'
try $T 'new frames go on in the meantime' '|| S.older_first ||' '||'
try $T 'what waited meanwhile is never sent' 'if (woken && !S.stopped)' 'if (false)'
try $T 'a slow link is asked again and again' '< 5 * NSEC_PER_SEC))' '< 0))'
try $T 'refused packet numbers are not counted' 'anx_replay_row_note(&S.row, r, h->addr1[0] & 1, c, *pn, 0);' ''
try $T 'a frame taken does not end the row' 'anx_ccmp_hdr_pn(iv), 1);' 'anx_ccmp_hdr_pn(iv), 0);'
CHIP_=8822c try $P 'the length of the ring is read from the card' 'BIT_PCI_BCNQ_FLAG |' 'rtw_read8(rtwdev, RTK_PCI_TXBD_BCN_WORK) | BIT_PCI_BCNQ_FLAG |'
try src/rtw88/linux/main.c 'a new start for one wrong answer or none' 'rtwdev->wrong_answers >= 2 && ' ''
try src/rtw88/linux/main.c 'a new start while the answers are still wrong' '++rtwdev->right_rounds >= 4' '++rtwdev->right_rounds >= 0'
try src/rtw88/linux/main.c 'right by chance is right again' 'if (anew)' 'if (false)'
try src/rtw88/linux/main.c 'nobody looks how a start was answered' 'max(rtw_wrong_answers(rtwdev, RTW_ANSWERS_LONG), 0)' '0'
try src/rtw88/linux/main.c 'a wish stays though the answers are wrong again' 'rtw_want_start(false);' ''
try $P 'a register that never tells wants a new start' 'wrong == reads ? -1 : wrong' 'wrong'
CHIP_=8822c try $P 'a place the card has not filled counts as a frame' '*(u32 *)skb->data = 0; /* ANX: see rtw_pci_dma_check */' ''
ODDLY=frames try src/rtw88/rtw88_card.c 'every complaint is written down' 'if (said >= SAY_MOST) {' 'if (false) {'
ODDLY=slow try src/rtw88/linux/efuse.c 'every byte of the fuses may take its time' '|| --left == 0' ''
ODDLY=lost try src/rtw88/linux/pci.c 'after a lost frame every frame is a mismatch' '(total_pkt_size + 1) % RX_TAG_MAX' '(rtwpci->rx_tag + 1) % RX_TAG_MAX'
ODDLY=scan CHIP_=8822c try src/rtw88/linux/mac80211.c 'a scan of a card given up is never over' 'clear_bit(RTW_FLAG_SCANNING, rtwdev->flags);' ''
ODDLY=paths try src/rtw88/linux/main.c 'a chip with one radio is started with two' ' && chip->rf_tbl[RF_PATH_B]' ''
ODDLY=paths CHIP_=8822c try src/rtw88/linux/rtw8822c.c 'a third antenna is written past the table' 'if (bw > RTW_CHANNEL_WIDTH_40 || nrx > RF_PATH_B)' 'if (false)'
ODDLY=short CHIP_=8822c try src/rtw88/linux/fw.c 'no memory for a copy of the scan packet leaves the packet' 'kfree_skb(skb);			/* ANX: after a failure too */' 'if (!ret) kfree_skb(skb);'
ODDLY=short CHIP_=8822c try src/rtw88/linux/fw.c 'no memory for the page of scan packets leaves them all' 'goto out;		/* ANX: the list is ours to free */' 'return ret;'
# the RTL8723BE's rings
L=src/rtw88/rtw88_linked.h; CHIP_=8723b
try $L 'a frame is put where its description goes' 'cpu_to_le32(skb_dma + LNK_HEADROOM)' 'cpu_to_le32(skb_dma)'
try $L 'the last place does not say that it is the last' 'if (idx == RTK_MAX_RX_DESC_NUM - 1)' 'if (false)'
try $L 'rings are changed under the card' 'rtw_write8(rtwdev, LNK_DMA_STOP, 0xff);' ''
try $L 'a place never reported done is waited for' 'if (!behind || READ_ONCE(*behind) & own)' 'if (true)'
try $L 'the ring of frames to send is no circle' '(i + 1) % ring->r.len * LNK_TX_SIZE' '(i + 1) * LNK_TX_SIZE'
try $L 'a frame is not said to be whole' 'cpu_to_le32(LNK_TX_FIRST | LNK_TX_LAST)' 'cpu_to_le32(LNK_TX_LAST)'
try $L 'the size of a frame is left out' 'd->buf_len = cpu_to_le16(len);' ''
try $P 'the queues stay stopped' 'rtw_write8(rtwdev, LNK_DMA_STOP, 0);' ''
try $P 'the card looks at another queue' 'BIT(rtw88_lnk_q[queue].kick)' 'BIT(queue)'
try $P 'a frame is never given to the card' 'rtw88_lnk_tx_give(lnk);' ''
try $P 'the answers are judged by a register of newer cards' 'rtw88_linked(rtwdev) ? LNK_RX_DESA : RTK_PCI_RXBD_DESA_MPDUQ' 'RTK_PCI_RXBD_DESA_MPDUQ'
CHIP_=8723b ODDLY=paths try src/rtw88/linux/main.c 'one wrong answer about the revision stays' 'hal->cut_version <= 6 && rtw_read32(rtwdev, REG_SYS_CFG1) == hal->chip_version' 'true'
wait; ok=$(ls "$r" | grep -c 'ok$')
echo "rtw88 mutants: $ok of $n caught"; [ "$ok" = "$n" ]
