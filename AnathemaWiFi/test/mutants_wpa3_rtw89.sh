#!/bin/bash
# mutants_wpa3_rtw89.sh: each part of WPA3 and of protected management frames in the Realtek driver taken out once; test/rtw89/test_wpa3
# must notice every time. From test/rtw89/run.sh: O (its objects and forwarding headers), RTW89_FW, CARD (-DCARD_8852A or nothing).
# PART=1/4 does a quarter of them, ONLY='some words' those with these words in their name
cd "$(dirname "$0")/.." || exit 1
. test/judge.sh
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host test/rtw89 "$t/test/"; cp -r ../shared "$d/"
R=src/rtw89 B=src/rtw89/Rtw89Backend.cpp S=src/rtw89/rtw89_sta.c J=src/wpa/wpa3_join.h C=src/crypto/ccmp.c
OBJ=$(ls "$O"/*.o | grep -v '/test_\|/test\.o\|/sta\.o\|/sending_card\.o\|/wpa_ccmp\.o\|/sleeping_card\.o')
CF="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -w ${CARD:-}"
sh "$t/test/host/forward.sh" "$d/inc"
bad=0; n=0; part=${PART:-1/1}
build() {       # FILE that has changed
	case $1 in
	*ccmp.c) nice -n 39 clang -g -w -fsanitize=address,undefined -I"$t/include" -I"$t/src/crypto" -c "$t/$C" -o "$d/ccmp.o" &&
		nice -n 39 clang -g -w -fsanitize=address,undefined -Iinclude -Isrc/crypto "$d/ccmp.o" src/crypto/aes.c test/host/test_ccmp.c -o "$d/ccmp.t" ;;
	*sta.c) (cd "$t" && nice -n 39 clang $CF -Isrc/rtw89/include -c test/rtw89/sending_card.c -o "$d/card.o") ;;
	*) (cd "$t" && nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control ${CARD:-} -I"$d/inc" -Isrc/iwl -c test/rtw89/test_wpa3.cpp -o "$d/t.o") ;;
	esac
}
link() { nice -n 39 clang++ -fsanitize=address,undefined $OBJ "$d"/{ccmp,card,t}.o -lpthread -o "$d/m"; }
run() {         # WHAT: 0, the test has noticed. A change to ccmp.c shows in its own test already, or in the driver's
	[ ! -e "$d/ccmp.t" ] || ! judge "$1" "$d/out" 100 "$d/ccmp.t" > /dev/null || return 0
	STOP=1 ASAN_OPTIONS=detect_leaks=0 judge "$1" "$d/out" "${LIMIT:-400}" "$d/m"
}
for f in $C $S $B; do build "$f" || exit 1; done
link && run nothing > "$d/said"; [ "$(cat "$d/said")" = 'NOT caught: nothing' ] || { echo "mutants_wpa3_rtw89: the unchanged driver fails"; tail -3 "$d/said" "$d/out"; exit 1; }
try() {         # FILE, WHAT, the text, what it becomes
	grep -qF -- "$3" "$1" || { echo "mutants_wpa3_rtw89: '$3' is not in $1"; bad=1; return; }
	case $2 in *"${ONLY:-}"*) ;; *) return ;; esac
	n=$((n + 1)); [ $((n % ${part#*/})) = $((${part%/*} - 1)) ] || return
	F=$3 T=$4 perl -0777 -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$1" > "$t/$1"
	if ! { build "$1" && link; } 2> "$d/err"; then echo "does not compile: $2"; head -3 "$d/err"; bad=1
	elif run "$2"; then echo "caught: $2: $SEEN"
	else bad=1; fi
	cp "$1" "$t/$1"; build "$1"
}
try $C 'the nonce without its bit for management frames' 'nonce[0] = 0x10' 'nonce[0] = 0'
try $C 'any MIC is right' 'return !bad;' 'return 1;'
try $S 'nothing sealed' 'S.pmf.on && S.pmf.keyed && anx_pmf_is_robust(s->data, s->len)' 'false'
try $S 'one packet number for all' 'anx_ccmp_mgmt_seal(S.ptk->key, (u64)atomic64_inc_return(&S.ptk->tx_pn)' 'anx_ccmp_mgmt_seal(S.ptk->key, 7'
try $S 'forged farewells are believed' 'return false;
	case ANX_PMF_ASK:' 'return false;
	case ANX_PMF_ASK:
		return true;'
try $S 'half in its name is passed on' '!(ours && believed(s))' '(ours && !believed(s))'
try $S 'only addr2 counts' '|| ether_addr_equal(h->addr2, S.sta->addr) || ether_addr_equal(h->addr3, S.sta->addr)))' '|| ether_addr_equal(h->addr2, S.sta->addr)))'
try $S 'only addr3 counts' '|| ether_addr_equal(h->addr2, S.sta->addr) || ether_addr_equal(h->addr3, S.sta->addr)))' '|| ether_addr_equal(h->addr3, S.sta->addr)))'
try $S 'disassociations are not looked at' '|| kind == 0x00a0' ''
try $S 'actions are not looked at' '|| kind == 0x00d0' ''
try $S 'what the card could not open is believed' '(!(flag & RX_FLAG_DECRYPTED) && !anx_ccmp_mgmt_open(S.ptk->key, f, s->len))' 'false'
try $S 'every frame is opened again' '!(flag & RX_FLAG_DECRYPTED) && ' ''
try $S 'old packet numbers are taken' '		if (!anx_ccmp_replay_check(&S.rx_ptk, anx_ccmp_replay_counter(f, s->len), anx_ccmp_hdr_pn(f + 24))) {' '		if (false) {'
try $S 'any key number' ' || f[27] >> 6' ''
try $S 'fragments are taken' ' || (f[22] & 0x0f)' ''
try $S 'short frames are opened' 's->len < 24 + ANX_CCMP_MORE || ' ''
try $S 'its questions are not answered' '		S.sa.reply = true;' ''
try $S 'the access point is never asked' '		S.sa.ask = true;' ''
try $S 'asked once only' '		wiphy_delayed_work_queue(w, &S.sa_work, 50);' ''
try $S 'no answer is no loss' '			S.ev.forgotten(S.evctx);' '			;'
try $S 'protection not begun' '		anx_pmf_start(&S.pmf, S.vif->addr, S.sta->addr, 1);' ''
try $S 'never keyed' '			anx_pmf_keyed(&S.pmf);' ''
try $S 'the management group key is not kept' 'r = anx_pmf_set_igtk(&S.pmf, kid, ipn, key, 16);' 'r = 1;'
try $S 'protection stays on after the link' '	anx_pmf_start(&S.pmf, S.zero_mac, S.zero_mac, 0);' ''
try $B 'the card is not told of the protection' '		r = rtw_sta_protect();' '		r = 0;'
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
try $B 'its scan entry is dropped between two tries' '					b->bss[i].valid = true;' ''
try $B 'the frames of WPA3 are not waited for' '		if (sub == 0xb0 && w3.heard(f + 24, len - 24)) {' '		if (false) {'
try $B 'the join does not end with the driver' 'return e & (EV_FW_ERROR | EV_QUIT) ? Wpa3Join::kEnd : ' 'return '
try $B 'the driver thread does not hear of its end' '					b->post(e & (EV_FW_ERROR | EV_QUIT));' ''
try $B 'sleep does not end the exchange' 'bool cancelled() { return b->joinCancelled(); }' 'bool cancelled() { return false; }'
try $B 'sleep does not end the handshake' '		if (!up) {' '		if (false) {'
try $B 'a farewell does not end the exchange' ' e & EV_DEAUTH ? Wpa3Join::kBye :' ''
try $B 'its comeback time is not kept' 'st == 30 && w3.protect && comebacks < 2' 'false'
try $B 'it may say so for ever' ' && comebacks < 2' ''
try $B 'it may say any time' '			if (later > 2000)
				later = 2000;' ''
try $B 'forgotten, and nothing happens' '(got & EV_FORGOTTEN) && linkState == kLinkUp' 'false'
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
echo "mutants_wpa3_rtw89 (${PART:-all}): $n in all, $([ $bad = 0 ] && echo ok || echo FAILED)"
exit $bad
