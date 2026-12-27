#!/bin/bash
# mutants_pmf_drv.sh: each part of the driver's side of protected management frames taken out once; test/host/test_pmf_drv
# must notice every time. From run.sh: OBJS (the driver's C objects), INC (the forwarding headers)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
B=src/iwl/IwlBackend.cpp; G=src/iwl/gen1/IwlGen1.inc; M=src/iwl/gen3/IwlMld.inc
bad=0; n=0
try() {         # FILE, WHAT, the line, what it becomes
	grep -qF -- "$3" "$1" || { echo "mutants_pmf_drv: '$3' is not in $1"; bad=1; return; }
	F=$3 T=$4 perl -0777 -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0' "$1" > "$t/$1"
	n=$((n + 1))
	if ! clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/iwl" "$t/test/host/test_pmf_drv.cpp" $OBJS -o "$t/m"; then echo "does not compile: $2"; bad=1
	elif ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/m" > /dev/null 2>&1; then echo "NOT caught: $2"; bad=1; fi
	cp "$1" "$t/$1"
}
try $B 'off without the switch' 'pmfCan = !said || arg;' 'pmfCan = said && arg;'
try $B 'WPA2 changes by itself' '!pmfWide && !anx_pmf_required(rsn, rsnLen)' 'false'
try $B 'the switch at 1 does nothing' '	pmfWide = said && arg;' '	pmfWide = false;'
try $B 'not even where it is required' '!pmfWide && !anx_pmf_required(rsn, rsnLen)' '!pmfWide'
try $B 'the switch does nothing' 'pmfCan && !(p.flags & kJoinExternalSupplicant)' 'true'
try $B 'the switch is on by itself' '(pmfCan ? kCapProtectedMgmt : 0)' 'kCapProtectedMgmt'
try $B 'never announced' '(pmfCan ? kCapProtectedMgmt : 0)' '0'
try $B 'macOS joins with its own supplicant' 'pmfCan && !(p.flags & kJoinExternalSupplicant)' 'pmfCan'
try $B 'a network that requires it is joined without' 'if (protect < 0) {' 'if (false) {'
try $B 'the request does not say so' 'if (protect > 0)
			anx_wpa_pmf_ie(&wpa);' 'if (false)
			anx_wpa_pmf_ie(&wpa);'
try $B 'agreed, but not noted' 'pmfStart(protect > 0);' 'pmfStart(false);'
try $B 'the key is in, but not noted' '			anx_pmf_keyed(&pmf);' ''
try $B 'the first management key is lost' '		if (ev & ANX_WPA_EV_INSTALL_IGTK)
			installIgtk();' ''
try $B 'the next management key is lost' '	if (ev & ANX_WPA_EV_INSTALL_IGTK)
		installIgtk();
' ''
try $B 'group frames are not looked at' 'return !group && !sealed;' 'return !sealed;'
try $B 'not decrypted, believed' '!(status & IWL_RX_MPDU_STATUS_DECRYPTED) || ' ''
try $B 'a wrong MIC, believed' ' || !(status & IWL_RX_MPDU_STATUS_MIC_OK)' ''
try $B 'an old number, believed' '		if (!fresh) {
			stats.rxDropped++;' '		if (false) {
			stats.rxDropped++;'
try $B 'a piece of a frame, believed' '(f[1] & 0x84) || (f[22] & 0x0f) || ' ''
try $B 'more pieces to come, believed' '(f[1] & 0x84)' '(f[1] & 0x80)'
try $B 'under another key, believed' 'f[24 + 3] >> 6 ||' ''
try $B 'to everybody under our key, believed' 'if (group || len < 24 + 8' 'if (len < 24 + 8'
try $B 'the verdict is not asked for' 'return v == ANX_PMF_PASS;' 'return true;'
try $B 'nothing is ever believed' 'return v == ANX_PMF_PASS;' 'return false;'
try $B 'nobody wakes for the question' '		events |= EV_SA_REPLY;' ''
try $B 'a line for every forged frame' '!pmfLogAt || now - pmfLogAt >= 10000' 'true'
try $B 'the question is not repeated' 'anx_pmf_poll(&pmf, nowMs(), ask)' 'ANX_PMF_IDLE'
try $B 'silence means nothing' 'if (t == ANX_PMF_LOST) {' 'if (false) {'
try $B 'the answer goes in clear' 'return sendFrame(hdr, sizeof hdr, body, len, true, true);' 'return sendFrame(hdr, sizeof hdr, body, len, false, true);'
try $B 'the answer is not marked' '{ 0xd0, 0x40 }' '{ 0xd0, 0 }'
try $B 'the question waits for the end of a scan' 'EV_EAPOL | EV_SA_REPLY : 0' 'EV_EAPOL : 0'
try $B 'the goodbye goes in clear' 'const bool sealed = pmfOn();' 'const bool sealed = false;'
try $B 'the keys stay after leaving' '	pmfStart(false);
' ''
try $B 'for ever again' 'comebacks < 2' 'true'
try $B 'as long as it says' '				if (later > 2000)
					later = 2000;' ''
try $B 'never again' 'comebacks < 2' 'false'
try $B 'again without protection as well' 'later && protect > 0 && comebacks' 'later && comebacks'
try $B 'switched off while it waits' 'if ((waitEvents(EV_QUIT, later) & EV_QUIT) || !up) {' 'if (IOSleep(later), false) {'
try $B 'the pairwise key without the mark' 'pmf.on ? IWL_SEC_KEY_FLAG_MFP : 0);' '0);'
try $B 'the wrong key flags' 'IWL_SEC_KEY_FLAG_MCAST_KEY | IWL_SEC_KEY_FLAG_MFP;' 'IWL_SEC_KEY_FLAG_MFP;'
try $B 'the key without its number' '	memcpy(&k.u.add.rx_seq, ipn, 6);
	int r' '	int r'
try $B 'a machine that stood still loses the link' 'still += took - wait;' ';'
try $B 'and for ever after waits longer' '			still = 0;
' ''
try $G '9260: the pairwise key without the mark' 'pmf.on ? STA_KEY_MFP : 0' '0'
try $G '9260: the key without its number' 'k.receive_seq_cnt = anx_ccmp_pn_le(ipn);' ''
try $M 'the station command says nothing' 's.mfp = pmf.on && ' 's.mfp = false && '
try $M 'the station command says it to firmware that does not know' ' && (fw.capa[IWL_UCODE_TLV_CAPA_STA_EXP_MFP_SUPPORT / 32] & 1u << IWL_UCODE_TLV_CAPA_STA_EXP_MFP_SUPPORT % 32)' ''
[ $bad = 0 ] && echo "mutants_pmf_drv: $n of $n caught"
exit $bad
