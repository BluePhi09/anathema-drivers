#!/bin/bash
# mutants_7000.sh: one rule of the 7000 family (7260, 3160, 7265, 7265D) taken away at a time; test/host/test_7260 must notice each,
# or test_pmf_drv with its 7260; group 8: test_8265. From run.sh: OBJS
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
sh "$t/test/host/forward.sh" "$d/inc"; INC=$d/inc      # the headers of the copy, not of the tree beside it
bad=0; n=0
build() {
	clang -fsanitize=address,undefined -w -O1 -I"$t/src/iwl" -c "$t/src/iwl/iwl_devices.c" -o "$t/dev.o" &&
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/iwl" "$t/test/host/$PROG.cpp" \
	    "$t/dev.o" $(tr ' ' '\n' <<< "$OBJS" | grep -v iwl_devices) -o "$t/m"
}
PROG=test_7260 RUN="optIn dCard country images badImages held scans stuckScan badNvm"
run() { ASAN_OPTIONS=detect_leaks=0 timeout 120 "$t/m" $RUN > "$t/out" 2>&1; }
try() {         # FILE, the text, what it becomes, [which occurrence]
	local k=${4:-1} rc
	F=$2 T=$3 K=$k perl -0pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T}; $k = $ENV{K} } $i = -1; while ($k--) { $i = index($_, $f, $i + 1); last if $i < 0 } $i >= 0 or die "not there\n"; substr($_, $i, length $f) = $t' "$1" > "$t/$1" ||
	    { echo "mutants_7000: '$2' ($k) is not in $1"; bad=1; cp "$1" "$t/$1"; return; }
	n=$((n + 1))
	if ! build; then echo "does not build: '$2' ($k)"; bad=1
	else run; rc=$?
		if [ $rc = 0 ]; then echo "NOT caught: '$2' ($k)"; bad=1
		elif [ $rc = 124 ]; then echo "only a time-out: '$2' ($k)"; bad=1; fi
		[ -z "${SHOW:-}" ] || echo "'$(head -1 <<< "$2")': $(tail -1 "$t/out" | cut -c1-150)"
	fi
	cp "$1" "$t/$1"
}
whole() { build && run || { echo "mutants_7000: $PROG fails without a mutant: $(grep FAIL "$t/out" | head -1)"; exit 1; }; }
whole
I=src/iwl/IwlBackend.cpp G=src/iwl/gen1/IwlGen1.inc E=src/iwl/gen1/IwlGen8000.inc S=src/iwl/gen1/IwlGen7000.inc H=src/iwl/gen1/iwl_gen1.h V=src/iwl/iwl_devices.h N=src/iwl/iwl_devices.c
if [ -z "${ONLY:-}" ] || [ "$ONLY" = M ]; then             # the bus and its messages, for all cards without MSI-X
RUN="join noMessages beaconFirst goneAtStart groupRefused"
try $G 'if (r && f8000 && !pairwise && !fwDead) {' 'if (false) {'
try $E 'f8000 && ms < 250 &&' 'f8000 && ms < 0 &&'
try $I ' && rd(CSR_HW_REV); }' '; }'
try $G $'		busOn();                                /* (the others: in confMsix()) */\n' ''
try $E 'return f8000 ? rd(CSR_INT) & intMask : IwlBackend::causesWait();' 'return IwlBackend::causesWait();'
RUN="storm"
try $E 'if (count > 0 && irqOn &&' 'if (false &&'
try $E '(rxRead - before) & (kRxQueueSize - 1)' '0'
try $E '		poller->setTimeoutMS(1);' ''
try $E 'return f8000 && anaStormTick(' 'return f8000 && false && anaStormTick('
try $E '		anaStormOver(&b->storm, b->pci, nullptr);' ''
RUN="join pairRefused"
try $I '			if (k) {                /* nothing' '			if (false) {                /* nothing'
RUN="optIn dCard country images badImages held scans stuckScan badNvm"
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = B ]; then
try $G '(!PE_parse_boot_argn("anxwifi_7000", &on, sizeof on) || !on)' 'false'
try $V '&& IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_7265D' ''
try $V '&& IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_7265D' '&& 0'
try $V ' || device == 0x095b)' ')'
try $V 'IWL_HW_REV_TYPE(hw_rev) == IWL_MAC_TYPE_7265D' 'hw_rev == 0x210'
try $N '? 29 : d->ucode_api' '? 17 : d->ucode_api'
try $N '"Intel Wireless-AC 7265D"' '"Intel Wireless-AC 7265"'
try $G $'	if (f7000)\n		apmgStart();' ''
try $S 'if (oscCard()) {' 'if (f7000) {'
try $S 'if (oscCard()) {' 'if (false) {'
try $S 'IODelay(20)' 'IODelay(2)'
try $S 'setPrph(APMG_PS_CTRL_REG, 0, APMG_PS_CTRL_MSK_PWR_SRC);' 'wrPrph(APMG_PS_CTRL_REG, APMG_PS_CTRL_MSK_PWR_SRC);'
try $G 'setPrph(APMG_PS_CTRL_REG, APMG_PS_CTRL_EARLY_PWR_OFF_RESET_DIS, 0);' ';'
try $G 'f8000 && !f7000 ? (cStep' 'f8000 ? (cStep'
try $G $'	if (f7000)\n		return loadImage7000(sec, n);' ''
try $S $'	setIntMask(CSR_INI_SET_MASK);\n' ''
try $S $'	wr(CSR_RESET, 0);\n' ''
try $S 'sec[done].addr != IWL_SEP_CPU1_CPU2 &&' ''
try $S 'if (!done) {' 'if (false) {'
try $S 'n == ALIVE_RESP_V1_LEN' 'false'
try $S 'n == ALIVE_RESP_V2_LEN' 'false'
try $S 'umac = le32(p + 56)' 'umac = le32(p + 60)'
try $S 'if (le16(p) != IWL_ALIVE_STATUS_OK)' 'if (false)'
try $G 'aliveScd ? aliveScd : rdPrph(SCD_SRAM_BASE_ADDR)' 'rdPrph(SCD_SRAM_BASE_ADDR)'
try $E $'	if (f7000)\n		apmgStop();\n	else\n' $'	if (!f7000)\n'
try $E 'if (oscCard())' 'if (f7000)'
try $E 'if (oscCard())' 'if (false)'
try $G $'	if (f7000) {                                    /* no secure boot' $'	if (false) {                                    /* no secure boot'
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = C ]; then
try $G 'if (f7000 && !grabNic()) {' 'if (false) {'
try $G $'	if (f7000)\n		releaseNic();' ''
try $S $'	if (!nicHold)\n		IwlBackend::releaseNic();' $'	IwlBackend::releaseNic();'
try $S $'	if (nicHold)\n		nicHold--;' $'	nicHold--;'
try $S $'	releaseNic();\n	return false;' $'	return false;'
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = D ]; then
try $G $'	if (f7000)\n		return readNvm7000();' ''
try $S 'hw[2 * NVM_7000_HW_ADDR + (i ^ 1)]' 'hw[2 * NVM_7000_HW_ADDR + i]'
try $H '22 + (ch - 100) / 4' '21 + (ch - 100) / 4'
try $H '34 + (ch - 149) / 4' '33 + (ch - 149) / 4'
# the country, which only the 7265D's firmware wants
try $S 'lar = capa(CAPA_LAR_SUPPORT);' 'lar = false;'
try $S 'lar = capa(CAPA_LAR_SUPPORT);' 'lar = true;'
try $G '!capa(IWL_UCODE_TLV_CAPA_CT_KILL_BY_FW)' 'false'
try $G '!capa(IWL_UCODE_TLV_CAPA_CT_KILL_BY_FW)' 'true'
try $G 'if (f7000) {                                    /* the answer has' 'if (false) {                                    /* the answer has'
try $G ' && (uint32_t)at < count)' ')'
try $S '|| nSw < (int)sizeof sw' ''
try $S 'nHw < 2 * (NVM_7000_HW_ADDR + 3) ||' ''
try $S 'if (!sure && !macRead)' 'if (false)'
try $S 'radio >> 12 & 0xf' 'radio >> 8 & 0'
try $S 'f7000 ? 44 : sizeof a' 'sizeof a'
try $S 'a.station_type = 0;' ';'
try $G 'if (!f7000 && sendCmd(WIDE_ID(LONG_GROUP, SCAN_CFG_CMD)' 'if (sendCmd(WIDE_ID(LONG_GROUP, SCAN_CFG_CMD)'
try $G $'	if (f7000)\n		return scan7000(q);' ''
try $G 'if (f7000 && n >= 12)' 'if (false)'
try $S 's.flags = c[0].channel_num <= 14;' 's.flags = 1;'
try $S 'directed ? LMAC_SCAN_CHANNEL_SSID0 : 0' '0'
try $S 's.max_out_time = s.suspend_time = 120;' ';'
try $S 'if (last)' 'if (false)'
try $S $'	if (!f7000)\n		return IwlBackend::sendScanAbort(last);' $'	if (true)\n		return IwlBackend::sendScanAbort(last);'
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = E ]; then
RUN="join groupCard"; whole
try $E $'	if (f7000)\n		return timeQuota7000(running);\n' ''
try $S 'running ? IWL_MAX_QUOTA : 0' '0'
try $S $'	for (auto &q : c.quotas)\n		q.id_and_color = FW_CTXT_INVALID;\n' ''
try $S 'c.quotas[0].id_and_color = kPhyId;' ';'
PROG=test_pmf_drv RUN=7260; whole
try $G $'	if (f7000)\n		return installMgmtKey7000(idx, key, ipn);\n' ''
try $S 'k.ctrl_flags = STA_KEY_FLG_CCM;' ';'
try $S 'memcpy(k.igtk, key, sizeof k.igtk);' ';'
try $S 'k.key_id = idx;' ';'
try $S 'k.receive_seq_cnt = anx_ccmp_pn_le(ipn);' ';'
fi
if [ -z "${ONLY:-}" ] || [ "$ONLY" = 8 ]; then             # what the 8265 and 8260 share with them, on test_8265's card
PROG=test_8265 RUN=beaconFirst; whole
try $E 'f8000 && ms < 250 &&' 'f7000 && ms < 250 &&'
RUN=groupRefused; whole
try $G 'if (r && f8000 && !pairwise && !fwDead) {' 'if (r && f7000 && !pairwise && !fwDead) {'
RUN=storm; whole
try $I 'if (!storming || ++stormLooks % 10 == 0)' 'if (true)'
try $I 'if (!storming || ++stormLooks % 10 == 0)' 'if (!storming)'
try $E 'if (count > 0 && irqOn &&' 'if (f7000 && count > 0 && irqOn &&'
try $E 'return f8000 && anaStormTick(' 'return f7000 && anaStormTick('
try $E '		anaStormOver(&b->storm, b->pci, nullptr);' ''
RUN=ringFull; whole         # (the timer looks at the causes and at the ring, either is enough here: only without both it is deaf)
try $I '			interrupt(nullptr, 0);
			irqCount = n;                   /* (it counts the card'"'"'s own) */
		} else {
			rxHandle();' '		} else {'
fi
echo "mutants_7000: $n, $([ $bad = 0 ] && echo all caught || echo NOT ALL CAUGHT)"
exit $bad
