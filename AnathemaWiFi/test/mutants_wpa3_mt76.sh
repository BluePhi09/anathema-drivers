#!/bin/bash
# mutants_wpa3_mt76.sh: each part of WPA3 and of protected management frames in the MediaTek driver taken out once; test/host/test_wpa3_mt76
# must notice every time. From test/run.sh: OBJS (the objects it links).
# PART=1/4 does a quarter of them, ONLY='some words' those with these words in their name
cd "$(dirname "$0")/.." || exit 1
. test/judge.sh
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/mt76/Mt76Backend.cpp J=src/wpa/wpa3_join.h
sh "$t/test/host/forward.sh" "$d/inc"
bad=0; n=0; part=${PART:-1/1}
T=test_wpa3_mt76
build() { (cd "$t" && nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -I"$d/inc" -Iinclude -Isrc/crypto -Isrc/mt76 \
	test/host/$T.cpp $OBJS -o "$d/m"); }
run() { STOP=1 ASAN_OPTIONS=detect_leaks=0 timeout "${LIMIT:-1500}" "$d/m" > "$d/out" 2>&1; }
build || exit 1
run || { echo "mutants_wpa3_mt76: the unchanged driver fails"; tail -3 "$d/out"; exit 1; }
try() {         # FILE, WHAT, then pairs: the text, what it becomes
	local f=$1 w=$2 a; shift 2
	case $w in *"${ONLY:-}"*) ;; *) return ;; esac
	n=$((n + 1)); [ $((n % ${part#*/})) = $((${part%/*} - 1)) ] || return
	while [ $# -gt 1 ]; do
		grep -qzF -- "$1" "$t/$f" || { echo "mutants_wpa3_mt76: '$1' is not in $f"; bad=1; cp "$f" "$t/$f"; return; }
		F=$1 T=$2 perl -0777 -i -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$t/$f"; shift 2
	done
	if ! build 2> "$d/err"; then echo "does not compile: $w"; grep -m3 error: "$d/err"; bad=1
	elif STOP=1 ASAN_OPTIONS=detect_leaks=0 judge "$w" "$d/out" "${LIMIT:-400}" "$d/m"; then echo "caught: $w: $SEEN"
	else bad=1; fi
	cp "$f" "$t/$f"
}
# is it really the access point's?
try $B 'every farewell is believed' "	if ((bye || sub == 0xd0) && !believed(f, &len, decrypted, keyId, pn, havePn))
		return;" ''
try $B 'action frames are not looked at' '(bye || sub == 0xd0) && !believed' 'bye && !believed'
try $B 'farewells are not looked at' '(bye || sub == 0xd0) && !believed' 'sub == 0xd0 && !believed'
try $B 'forged farewells are believed' '	if (v != ANX_PMF_PASS) {' '	if (v != ANX_PMF_PASS && v != ANX_PMF_ASK) {'
try $B 'protection only when the frame is sealed' '	if (!pmf.on && !sealed) {' '	if (!sealed) {'
try $B 'old packet numbers are taken' 'replayed = !anx_ccmp_replay_check(&rxPtk, ANX_CCMP_CTR_MGMT, pn);' ''
try $B 'the numbers of data count for them too' 'anx_ccmp_replay_check(&rxPtk, ANX_CCMP_CTR_MGMT, pn)' 'anx_ccmp_replay_check(&rxPtk, 0, pn)'
try $B 'what the card could not open is believed' 'pmf.keyed && decrypted && havePn' 'pmf.keyed && havePn'
try $B 'any key number' '&& !keyId && !(f[4] & 1)' '&& !(f[4] & 1)'
try $B 'fragments are taken' ' && !(f[1] & 0x84) && !(f[22] & 0x0f)' ''
try $B 'a farewell without a reason' '	if (ok && (f[0] & 0xf0) != 0xd0 && n < 26)
		ok = false; ' ''
try $B 'another network under its address' 'if (!sender || !network || linkState == kLinkDown) {' 'if (!sender || linkState == kLinkDown) {'
try $B 'another sender in its network' 'if (!sender || !network || linkState == kLinkDown) {' 'if (!network || linkState == kLinkDown) {'
try $B 'half in its name is not counted' '			stats.rxDropped++;              /* only half' '			;              /* only half'
try $B 'dropped, and nobody counts it' 'stats.rxDropped += v == ANX_PMF_DROP;' ''
# the questions
try $B 'its questions are not answered' '(v == ANX_PMF_REPLY ? sa.reply : sa.ask) = true;' 'if (v != ANX_PMF_REPLY) sa.ask = true;'
try $B 'the access point is never asked' '(v == ANX_PMF_REPLY ? sa.reply : sa.ask) = true;' 'if (v == ANX_PMF_REPLY) sa.reply = true;'
try $B 'nobody wakes the thread for them' '		events |= EV_SA;' ''
try $B 'asked once only' '		if (linkState == kLinkUp && ((got & EV_SA) || pmf.query))' '		if (linkState == kLinkUp && (got & EV_SA))'
try $B 'asked once a second' 'pmf.query ? 50 : 1000' '1000'
try $B 'no answer is no loss' '	if (t == ANX_PMF_LOST) {' '	if (false) {'
try $B 'the reply is not what was asked' '	memcpy(reply, sa.replyBody, sizeof reply);' '	memset(reply, 0, sizeof reply);'
# what we send, and the keys
try $B 'nothing sealed' 'bool protect = pmf.on && pmf.keyed && anx_pmf_is_robust(f, 24 + len);' 'bool protect = false;'
try $B 'sealed before there is a key' 'pmf.on && pmf.keyed && anx_pmf_is_robust(f, 24 + len)' 'pmf.on && anx_pmf_is_robust(f, 24 + len)'
try $B 'everything sealed' 'pmf.on && pmf.keyed && anx_pmf_is_robust(f, 24 + len)' 'pmf.on && pmf.keyed'
try $B 'action frames on the queue of the farewells' 'fc0 == 0xd0 ? TX_ACTION : TX_MGMT' 'TX_MGMT'
try $B 'farewells on the voice queue' 'fc0 == 0xd0 ? TX_ACTION : TX_MGMT' 'TX_ACTION'
try $B 'protection not begun' '	anx_pmf_start(&pmf, mac, cur.r.bssid, w3.protect);' ''
try $B 'never keyed' '			anx_pmf_keyed(&pmf);' ''
try $B 'protection stays on after the link' '		anx_pmf_start(&pmf, nobody, nobody, 0);' ''
try $B 'no pairwise key, and it goes on' '			if (installKey(true, 0, anx_wpa_tk(&wpa), 16, nullptr) && w3.protect) {' '			if (installKey(true, 0, anx_wpa_tk(&wpa), 16, nullptr) && false) {'
try $B 'the key for all is not kept' 'int r = anx_pmf_set_igtk(&pmf, (unsigned)wpa.igtk_id, wpa.igtk_ipn, wpa.igtk, sizeof wpa.igtk);' 'int r = 1;'
try $B 'the key for all is not installed at the join' '		if (w3.protect && (ev & (ANX_WPA_EV_INSTALL_IGTK | ANX_WPA_EV_INSTALL_GTK)))
			installIgtk();' ''
try $B 'nor at a new group key' '	if (w3.protect && (ev & (ANX_WPA_EV_INSTALL_IGTK | ANX_WPA_EV_INSTALL_GTK)))
		installIgtk();' ''
# what is offered and said
# (a whole start shows these)
T=test_start_mt76
try $B 'the switch does nothing' '	w3.allow(true);' '	w3.saeCan = w3.pmfCan = true;'
try $B 'never allowed' '	w3.allow(true);' ''
T=test_wpa3_mt76
try $B 'announced though the switch is off' '(w3.saeCan ? kWiFiSecWPA3SAE : 0)' 'kWiFiSecWPA3SAE'
try $B 'protection announced always' '(w3.pmfCan ? kCapProtectedMgmt : 0)' 'kCapProtectedMgmt'
try $B 'protection never announced' '(w3.pmfCan ? kCapProtectedMgmt : 0)' '0'
try $B 'macOS is told WPA2' 'i->security = w3.security(openNet);' 'i->security = openNet ? kWiFiSecOpen : kWiFiSecWPA2PSK;'
# the join
try $B 'macOS hears of each try' '	if (!w3.hold(state, reason))
' ''
try $B 'macOS hears of none' 'void say(int reason) { b->client->wifiLinkChanged(kLinkDown, reason); }' 'void say(int) {}'
try $B 'the frames of WPA3 are not waited for' 'if (sub == 0xb0 && w3.heard(f + 24, len - 24)) {' 'if (false) {'
try $B 'nobody wakes the join for them' '			events |= EV_AUTH;
			IOLockWakeup(evLock, &events, false);
			IOLockUnlock(evLock);
			return;' '			IOLockUnlock(evLock);
			return;'
try $B 'the join does not end with the driver' 'return e & (EV_FW_ERROR | EV_QUIT) ? Wpa3Join::kEnd : ' 'return '
try $B 'the driver thread does not hear of its end' '					b->post(e & (EV_FW_ERROR | EV_QUIT)); ' ''
# (either of the two is enough for it)
try $B 'an unload does not call a join off' '			if (got & (EV_FW_ERROR | EV_QUIT))
				post(got & (EV_FW_ERROR | EV_QUIT));' '' '|| (events & EV_QUIT);' ';'
try $B 'sleep does not end the exchange' 'bool cancelled() { return b->joinCancelled(); }' 'bool cancelled() { return false; }'
try $B 'sleep does not end the handshake' '		if (!up) {      /* sleep: it waits' '		if (false) {      /* sleep: it waits'
try $B 'a farewell does not end the exchange' ' e & EV_DEAUTH ? Wpa3Join::kBye :' ''
try $B 'the channel is not kept for the exchange' '				if (joinStayShort(nowMs(), b->rocSince, kJoinRocMs)) {' '				if (false) {'
try $B 'its comeback time is not kept' 'st == 30 && w3.protect && comebacks < 2' 'false'
try $B 'it may say so for ever' ' && comebacks < 2' ''
try $B 'it may say any time' '				if (later > 2000)
					later = 2000;' ''
try $B 'an unload waits for the comeback' 'if (waitEvents(EV_QUIT, later) & EV_QUIT)
					post(EV_QUIT);' 'IOSleep(later);'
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
echo "mutants_wpa3_mt76 (${PART:-all}): $n in all, $([ $bad = 0 ] && echo ok || echo FAILED)"
exit $bad
