#!/bin/bash
# mutants_wpa3_qwx.sh: each part of WPA3 and of protected management frames in the Qualcomm driver taken out once; test/host/test_wpa3_qwx
# (qwx.c: test_mgmt_qwx) must notice every time. From test/run.sh: OBJS (the C objects), INC (the forwarding headers), NOINC.
# PART=1/4 does a quarter of them, ONLY='some words' those with these words in their name
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/qwx/QwxBackend.cpp Q=src/qwx/qwx.c J=src/wpa/wpa3_join.h
sh "$t/test/host/forward.sh" "$d/inc"
# the first failure ends a run, but says what it was
sed -i 's/if (getenv("STOP")) { fflush(stdout); _exit(1); } \(printf.*putchar(.\\n.);\)/\1 if (getenv("STOP")) { fflush(stdout); _exit(1); }/' "$t/test/host/wpa3_ap.h"
bad=0; n=0; part=${PART:-1/1}
run() {         # FILE that has changed; 2: it does not compile
	case $1 in
	*qwx.c) nice -n 39 clang -std=gnu11 -g -fsanitize=address,undefined -fno-sanitize=alignment -O1 -w -ffunction-sections -fdata-sections -I"$NOINC" -I"$t/src/qwx" \
			"$t/test/host/test_mgmt_qwx.c" -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$d/m" 2> "$d/err" || return 2 ;;
	*) (cd "$t" && nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -I"$d/inc" -Isrc/crypto -Isrc/qwx \
			test/host/test_wpa3_qwx.cpp $OBJS -o "$d/m") 2> "$d/err" || return 2 ;;
	esac
	STOP=1 ASAN_OPTIONS=detect_leaks=0 timeout "${LIMIT:-1500}" nice -n 39 "$d/m" > "$d/out" 2>&1; r=$?
	[ $r != 124 ] || return 3               # time ran out: says nothing
	[ $r = 0 ] || return 1
}
for f in $Q $B; do run "$f" || { echo "mutants_wpa3_qwx: the unchanged driver fails"; tail -3 "$d/err" "$d/out"; exit 1; }; done
try() {         # FILE, WHAT, the text, what it becomes
	F=$3 perl -0777 -ne 'BEGIN { $f = $ENV{F} } exit(index($_, $f) < 0)' "$1" || { echo "mutants_wpa3_qwx: '$3' is not in $1"; bad=1; return; }
	case $2 in *"${ONLY:-}"*) ;; *) return ;; esac
	n=$((n + 1)); [ $((n % ${part#*/})) = $((${part%/*} - 1)) ] || return
	F=$3 T=$4 perl -0777 -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$1" > "$t/$1"
	run "$1"
	case $? in
	0) echo "NOT caught: $2"; bad=1 ;;
	1) echo "caught: $2: $(grep -am1 'FAIL\|ERROR\|KIT' "$d/out" | cut -c1-110)" ;;
	3) echo "NO ANSWER in time: $2"; bad=1 ;;
	*) echo "does not compile: $2"; head -3 "$d/err"; bad=1 ;;
	esac
	cp "$1" "$t/$1"
}
try $Q 'what the card could not decrypt is handed on' 'WMI_RX_STATUS_ERR_DECRYPT |' '0 |'
try $Q 'what it had no key for is handed on' 'WMI_RX_STATUS_ERR_KEY_CACHE_MISS |' '0 |'
try $Q 'a wrong MIC is handed on' 'if (rx_ev.status & WMI_RX_STATUS_ERR_MIC) {' 'if (0) {'
try $Q 'the firmware is not told of the protection' 'cmd->peer_flags |= WMI_PEER_PMF;' ';'
try $B 'nothing sealed' 'if (pmf.on && pmf.keyed)
			pn = ++mgmtTxPn;' ''
try $B 'one packet number for all' 'pn = ++mgmtTxPn;' 'pn = 7;'
try $B 'no room for the MIC' 'len += ANX_CCMP_MORE;' 'len += ANX_CCMP_HDR;'
try $B 'not marked as protected' 'f[1] |= 0x40;
		len +=' 'len +='
try $B 'all is protected, ours or not' 'if (anx_pmf_is_robust(f, len)) {' 'if (true) {'
try $B 'forged farewells are believed' 'return v == ANX_PMF_PASS;' 'return v == ANX_PMF_PASS || v == ANX_PMF_ASK;'
try $B 'half in its name is passed on' 'v = anx_pmf_rx(&pmf, f, &n, sealed, nowMs(), trid, out);
		len = (uint32_t)n;
	}' 'v = anx_pmf_rx(&pmf, f, &n, sealed, nowMs(), trid, out);
		len = (uint32_t)n;
	} else if (!sealed) v = ANX_PMF_PASS;'
try $B 'only addr2 counts' '(!memcmp(f + 10, cur.r.bssid, 6) || !memcmp(f + 16, cur.r.bssid, 6)) && !believed' '!memcmp(f + 10, cur.r.bssid, 6) && !believed'
try $B 'only addr3 counts' '(!memcmp(f + 10, cur.r.bssid, 6) || !memcmp(f + 16, cur.r.bssid, 6)) && !believed' '!memcmp(f + 16, cur.r.bssid, 6) && !believed'
try $B 'whoever it is for' ' && (group || !memcmp(f + 4, mac, 6));' ';'
try $B 'disassociations are not looked at' '(sub == 0xc0 || sub == 0xa0 || sub == 0xd0) &&' '(sub == 0xc0 || sub == 0xd0) &&'
try $B 'actions are not looked at' '(sub == 0xc0 || sub == 0xa0 || sub == 0xd0) &&' '(sub == 0xc0 || sub == 0xa0) &&'
try $B 'a protected frame to all is taken' 'ok = !group && pmf.keyed &&' 'ok = pmf.keyed &&'
try $B 'a protected frame before there is a key' '!group && pmf.keyed && len' '!group && len'
try $B 'old packet numbers are taken' 'anx_ccmp_hdr_pn(f + 24) > mgmtRxPn' 'true'
try $B 'the last one is taken twice' 'anx_ccmp_hdr_pn(f + 24) > mgmtRxPn' 'anx_ccmp_hdr_pn(f + 24) >= mgmtRxPn'
try $B 'the number is not kept' 'mgmtRxPn = anx_ccmp_hdr_pn(f + 24);' ''
try $B 'a new key begins with the old numbers' '		mgmtRxPn = 0;
		IOLockUnlock' '		IOLockUnlock'
try $B 'any key number' ' && !(f[27] >> 6)' ''
try $B 'fragments are taken' ' && !(f[22] & 0x0f)' ''
try $B 'more fragments are taken' '!(f[1] & 0x84)' '!(f[1] & 0x80)'
try $B 'short frames are opened' 'len >= 24 + ANX_CCMP_MORE && ' ''
try $B 'its header stays in' 'f += ANX_CCMP_HDR;' ''
try $B 'the MIC stays in' 'len -= ANX_CCMP_MORE;' 'len -= ANX_CCMP_HDR;'
try $B 'its questions are not answered' '		sa.reply = true;' ''
try $B 'the access point is never asked' '		sa.ask = true;' ''
try $B 'nobody is told to answer' '		events |= EV_SA;
' ''
try $B 'asked once only' '			t = anx_pmf_poll(&pmf, nowMs(), ask);' '			;'
try $B 'asked as seldom as the tick comes' 'pmf.query ? 50 : 1000' '1000'
try $B 'no answer is no loss' '	if (t == ANX_PMF_LOST) {' '	if (false) {'
try $B 'what was never sent counts' '			pmf.asked--; ' '			; '
try $B 'a scan counts against it' '		if (away)' '		if (false)'
try $B 'a scan ends with its question' '		if (!(got & EV_SA))' '		if (true)'
try $B 'nothing is answered during a scan' '		saWork(true);                   /*' '		;                   /*'
try $B 'the farewell goes with its key' 'for (int i = 0; pmf.on && i < 90; i++) {' 'for (int i = 0; false; i++) {'
try $B 'it is waited for for ever' 'pmf.on && i < 90;' 'pmf.on;'
try $B 'protection not begun' '	anx_pmf_start(&pmf, mac, cur.r.bssid, w3.protect);' ''
try $B 'protection though it was not agreed' 'anx_pmf_start(&pmf, mac, cur.r.bssid, w3.protect)' 'anx_pmf_start(&pmf, mac, cur.r.bssid, 1)'
try $B 'never keyed' '		anx_pmf_keyed(&pmf);' ''
try $B 'the management group key is not kept' 'int r = anx_pmf_set_igtk(&pmf, (unsigned)wpa.igtk_id, wpa.igtk_ipn, wpa.igtk, ANX_IGTK_LEN);' 'int r = 1;'
try $B 'protection stays on after the link' '		anx_pmf_start(&pmf, zeroMac, zeroMac, 0);' ''
try $B 'what was left to say stays' '		bzero(&sa, sizeof sa);' ''
try $B 'the card is not told of the protection' '	j.pmf = w3.protect;' ''
try $B 'the card is always told of a protection' '	j.pmf = w3.protect;' '	j.pmf = 1;'
try $B 'not on by itself' '	w3.allow(true);' ''
try $B 'announced though the switch is off' '(w3.saeCan ? kWiFiSecWPA3SAE : 0)' 'kWiFiSecWPA3SAE'
try $B 'protection announced always' '(w3.pmfCan ? kCapProtectedMgmt : 0)' 'kCapProtectedMgmt'
try $B 'protection never announced' '(w3.pmfCan ? kCapProtectedMgmt : 0)' '0'
try $B 'the key for all is not installed at the join' '		if (ev & ANX_WPA_EV_INSTALL_IGTK)
			installIgtk();' ''
try $B 'nor at a new group key' '	if (ev & ANX_WPA_EV_INSTALL_IGTK)
		installIgtk();' ''
try $B 'macOS hears of each try' '	if (!w3.hold(state, reason))
' ''
try $B 'macOS hears of none' 'void say(int reason) { b->client->wifiLinkChanged(kLinkDown, reason); }' 'void say(int) {}'
try $B 'its scan entry is dropped between two tries' '					x.valid = true;' ''
try $B 'the frames of WPA3 are not waited for' 'if (sub == 0xb0 && w3.heard(f + 24, len - 24)) {' 'if (false) {'
try $B 'the join does not end with the driver' 'return e & (EV_FW_ERROR | EV_QUIT) ? Wpa3Join::kEnd : ' 'return '
try $B 'the driver thread does not hear of its end' '					b->post(e & (EV_FW_ERROR | EV_QUIT));' '					;'
try $B 'sleep does not end the exchange' 'bool cancelled() { return b->joinCancelled(); }' 'bool cancelled() { return false; }'
try $B 'sleep does not end the handshake' '		if (!up) {' '		if (false) {'
try $B 'a farewell does not end the exchange' ' e & EV_DEAUTH ? Wpa3Join::kBye :' ''
try $B 'its comeback time is not kept' 'st == 30 && w3.protect && comebacks < 2' 'false'
try $B 'it may say so for ever' ' && comebacks < 2' ''
try $B 'it may say any time' '				if (later > 2000)
					later = 2000;' ''
try $B 'macOS is told WPA2' 'w3.security(openNet)' '(openNet ? kWiFiSecOpen : kWiFiSecWPA2PSK)'
try $J 'the password stays after a join that never began' '(an attempt may end before its exchange began) */
			anxWipe(&sae, sizeof sae);' '*/'
try $J 'its frames are still waited for after a join that never began' '			wanted = false;' ''
try $J 'the exchange stays in memory' '		anxWipe(&sae, sizeof sae);
		return r;' '		return r;'
try $J 'told twice' '(tried || held)' '(tried)'
try $J 'the protection is not looked for' 'if (r < 0) {' 'if (false) {'
try $J 'WPA3 without protected management frames' 'anx_pmf_negotiate(rsn, len, pmfCan, 1) < 0' 'false'
try $J 'WPA2 changes by itself' '!pmfWide && !anx_pmf_required(rsn, len)' 'false'
try $J 'its own supplicant joins a protected network' 'pmfCan && !(p.flags & kJoinExternalSupplicant)' 'pmfCan'
try $J 'WPA3 where it is not offered' '			if (!anx_sae_offered(rsn, len, &must)) {' '			if (false) {'
echo "mutants_wpa3_qwx (${PART:-all}): $n in all, $([ $bad = 0 ] && echo ok || echo FAILED)"
exit $bad
