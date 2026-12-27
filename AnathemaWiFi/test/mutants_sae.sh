#!/bin/bash
# mutants_sae.sh: each check of WPA3-Personal taken out once; test_sae (sae.c, the curve) or test_sae_drv (wpa.c, the driver)
# must notice every time. From run.sh: OBJS (the driver's C objects), INC (the forwarding headers). JOBS at a time
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
C="src/crypto/sha2.c src/crypto/sha1.c src/crypto/hmac.c src/crypto/ec_p256_m31.c src/wpa/sae.c test/host/test_sae.c"
S=src/wpa/sae.c; W=src/wpa/wpa.c; B=src/iwl/IwlBackend.cpp; E=src/crypto/ec_p256_m31.c; n=0
one() {         # N FILE WHAT FROM TO
	t=$d/$1/AnathemaWiFi; mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/$1/"
	grep -qF -- "$4" "$2" || { echo "'$4' is not in $2" > "$d/$1.bad"; return; }
	F=$4 T=$5 perl -0777 -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); exit 9 if $i < 0; substr($_, $i, length $f) = $t' "$2" > "$t/$2" || { echo "its text is not in $2 any more: $3" > "$d/$1.bad"; return; }
	case $2 in
	$S|$E) (cd "$t" && nice -n 39 clang -w -O2 $C -o "$d/$1.x") || { echo "does not compile: $3" > "$d/$1.bad"; return; } ;;
	*) nice -n 39 clang -w -O1 -g -fsanitize=address,undefined -c "$t/$W" -o "$d/$1.o" &&
	   nice -n 39 clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/iwl" "$t/test/host/test_sae_drv.cpp" $(echo $OBJS | tr ' ' '\n' | grep -v '/wpa\.c\.o$') "$d/$1.o" -o "$d/$1.x" || { echo "does not compile: $3" > "$d/$1.bad"; return; } ;;
	esac
	ASAN_OPTIONS=detect_leaks=0 timeout ${LIMIT:-600} "$d/$1.x" > /dev/null 2>&1; r=$?
	[ $r = 0 ] && echo "NOT caught: $3" > "$d/$1.bad"
	# a slow computer isn't a test that noticed: only a mutant that waits for ever by design may end this way
	case $r,$3 in 124,*'without end'*) ;; 124,*) echo "ran out of time, nothing shown: $3" > "$d/$1.bad" ;; esac
	rm -rf "$d/$1" "$d/$1.x"
}
try() { n=$((n + 1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-6}" ]; do wait -n; done; one $n "$@" & }
try $S 'its scalar out of range' '!scalar_good(scalar) || !timing' '!timing'
try $S 'our scalar sent back' '!timingsafe_bcmp(scalar, s->scalar, 32) || ' ''
try $S 'our element sent back' ' || !timingsafe_bcmp(element, s->element, 64)' ''
try $S 'the confirm is not compared' '	if (!same)' '	if (0)'
try $S 'a confirm compared in part' 'timingsafe_bcmp(mac, f + 2, 32)' 'timingsafe_bcmp(mac, f + 2, 31)'
try $S 'a second commit' 'if (s->state != ANX_SAE_COMMITTED)
			return ANX_SAE_IGNORED;' ''
try $S 'the other form' 'st != (s->h2e ? ST_H2E : ST_OK) || ' ''
try $S 'another group' ' || le16(f) != GROUP || !tail' ' || !tail'
try $S 'rejected groups' '			return 0;
		n -= 2u' '			;
		n -= 2u'
try $S 'tokens without end' 's->tokens >= ANX_SAE_TOKENS' '0'
try $S 'the first good try does not stay' 'good & (found ^ 1)' 'good'
try $S 'the sign of y' 'x, seed[31] & 1)' 'x, 0)'
try $S 'scalar 0 and 1 of our own' 'if (!scalar_good(s->scalar))' 'if (0)'
try $S 'the carry of the sum' 'pick(c | (less ^ 1)' 'pick((less ^ 1)'
try $S 'not wiped' '	explicit_bzero(s, sizeof *s);' ''
# (add() and the mul() after it both say no: only without the two is it open)
try $S 'a sum of nothing' 'ok &= br_ec_p256_m31.add(a, b, 65, GROUP);
	if (ok & 1)
		ok &= br_ec_p256_m31.mul(a, 65, s->rand, 32, GROUP);' 'br_ec_p256_m31.add(a, b, 65, GROUP);
		br_ec_p256_m31.mul(a, 65, s->rand, 32, GROUP);'
try $E 'u = 0' 'CCOPY(zero, x1, t, sizeof t);' ''
try $E 'x beyond the prime' 'ok = reduce_final_f256(x) ^ 1;' 'reduce_final_f256(x); ok = 1;'
try $W 'the offer taken out of the beacon' 'n != (size_t)w->ap_xe_len' '0'
try $W 'required, not said' '	if (required)' '	if (0)'
try $W 'the MIC of WPA2' '	if (sae) {
		AES_CMAC' '	if (0) {
		AES_CMAC'
try $B 'off without the switch' 'saeCan = pmfCan && (!PE' 'saeCan = pmfCan && !(!PE'
try $B 'a failure is told before the second try' 'if (state == kLinkDown && saeHold && ' 'if (0 && '
try $B 'the failure is never told' '	if (saeHeld) {
		saeHeld = false;' '	if (0) {
		saeHeld = false;'
try $B 'no way back to WPA2' 'psk = tired || attempt || nowMs() - t0 > kSaeTwiceMs;' 'psk = false;'
try $B 'WPA2 after one refused password' 'password ? 2 : ' 'password ? 6 : '
try $B 'refused passwords are not counted' 'password ? 2 : ' 'password ? 0 : '
try $B 'a refused association is forgotten' 'saeStep == kSaeDone ? SaeFails::kEnough : 3' 'saeStep == kSaeDone ? 0 : 3'
try $B 'the failures are not remembered' 'bool psk = saeFails.tired(p.ssid, p.ssidLen, t0);' 'bool psk = false;'
try $B 'a success is not remembered' '				saeFails.good();' '				;'
try $B 'a router starting anew counts as bad at WPA3' '			saeFails = before; ' '			; '
try src/wpa/sae_fails.h 'WPA2 for good' ' && now - at < kForget' ''
try $B 'goes on after being called off' 'r == kWiFiErrNotUp || joinCancelled()' 'false'
try $B 'WPA3 without protected management frames' '(psk || anx_pmf_negotiate(rsn, rsnLen, pmfCan, 1) < 0)' '(psk)'
try $B 'WPA2 where only WPA3 is offered' '&& anx_rsn_offers_psk(rsn, rsnLen) &&' '&&'
try $B 'WPA2 taken for WPA3' 'saeLink ? kWiFiSecWPA3SAE' 'false ? kWiFiSecWPA3SAE'
try $B 'the silent access point is looked for again' '				s.valid = true;' '				;'
try $B 'the switch does nothing' 'wpa3 && saeCan' 'wpa3'
try $B 'announced without the switch' '(saeCan ? kWiFiSecWPA3SAE : 0)' 'kWiFiSecWPA3SAE'
try $B 'without the other switch' 'saeCan = pmfCan && ' 'saeCan = '
try $B 'without protected management frames' '!(p.flags & kJoinExternalSupplicant), wpa3);' '!(p.flags & kJoinExternalSupplicant), 0);'
try $B 'where it is not offered' 'if (!anx_sae_offered(' 'if (0 && !anx_sae_offered('
try $B 'our confirm is forgotten' 'if (saeGot && send) {' 'if (0) {'
try $B 'commits without end' 'commits >= 3 + (int)sae.tokens' 'false'
try $B 'the exchange stays in memory' '		anxWipe(&sae, sizeof sae);
		if (r && joinCancelled()) {' '		if (r && joinCancelled()) {'
try $B 'the first frame counts' '		if (saeWanted && sub == 0xb0) {' '		if (saeWanted && sub == 0xb0 && !saeGot) {'
try $B 'a full queue' 'saeGot < 4 && ' ''
try $B 'quitting' 'if (got & (EV_DEAUTH | EV_QUIT))' 'if (false)'
try $B 'a goodbye in the middle' 'if (got & (EV_DEAUTH | EV_QUIT))' 'if (got & EV_QUIT)'
try $B 'a refusal does not end it' '					return sae.status == 15 || sae.status == 1 ? (int)kWiFiErrAuth : sae.status;' '					break;'
try $B 'a refusal taken for a wrong password' '(int)kWiFiErrAuth : sae.status;' '(int)kWiFiErrAuth : (int)kWiFiErrAuth;'
try $B 'the front end hears of a wrong password' 'doDisconnect(r > 0 ? (uint16_t)r : 1, false);' 'doDisconnect(1, false);'
try $B 'silence taken for a wrong password' 'return confirms ? kWiFiErrTimeout : 16;' 'return kWiFiErrTimeout;'
try $B 'a goodbye taken for a wrong password' 'confirms ? kWiFiErrAuth : 16;' 'kWiFiErrAuth;'
try $B 'the log does not name the tokens' 'sae.status == 76 ?' 'false ?'
try $B 'the exchange goes on as the machine goes to sleep' 'while (nowMs() < deadline && !joinCancelled()) {' 'while (nowMs() < deadline) {'
try $B 'the handshake goes on as the machine goes to sleep' '		if (!up) {                              /* powerOff() waits' '		if (false) {                              /* powerOff() waits'
try $B 'a wrong password is not named' '	if (wrong) {' '	if (false) {'
wait
r=0; for i in $(seq 1 $n); do [ -f "$d/$i.bad" ] && { r=1; echo "mutants_sae: $(cat "$d/$i.bad")"; }; done
[ $r = 0 ] && echo "mutants_sae: all $n caught"; exit $r
