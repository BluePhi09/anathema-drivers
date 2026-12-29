#!/bin/bash
# each line takes one check out of src/wpa/pmf.c or wpa.c; test_pmf must notice every one
set -eu
cd "$(dirname "$0")/.." || exit 1
. test/judge.sh
t=$(mktemp -d); mkdir -p "$t/src" "$t/test"
cp -r src/crypto src/wpa "$t/src/"; cp test/test_pmf.c "$t/test/"
bad=0 n=0
while IFS='@' read -r file from to; do
	[ -n "$file" ] || continue
	cp src/wpa/pmf.c src/wpa/wpa.c "$t/src/wpa/"
	F=$from T=$to perl -0pi -e 'BEGIN{($f,$r)=@ENV{qw(F T)}} $c=s/\Q$f\E/$r/; END{exit !$c}' "$t/src/wpa/$file" || { echo "NOT FOUND $from"; bad=1; continue; }
	(cd "$t"; clang -w -fsanitize=address -Isrc/crypto src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c test/test_pmf.c -o m) || { echo "DOES NOT BUILD $from"; bad=1; continue; }
	n=$((n + 1))
	judge "$from" "$t/out" 100 "$t/m" || bad=1
done <<'M'
pmf.c@if (ipn <= p->igtk[kid - 4].ipn) {@if (0) {
pmf.c@if (ipn <= p->igtk[kid - 4].ipn) {@if (ipn < p->igtk[kid - 4].ipn) {
pmf.c@if (timingsafe_bcmp(mic, e + 10, 8) != 0) {@if (0) {
pmf.c@aad[1] = f[1] & ~(0x08@aad[1] = f[1] & ~(0x00
pmf.c@AES_CMAC_Update(&ctx, zero, 8);@AES_CMAC_Update(&ctx, f + len - 8, 8);
pmf.c@if (p->igtk[kid - 4].set && !timingsafe_bcmp@if (0 && !timingsafe_bcmp
pmf.c@*len -= ANX_MMIE_LEN;@
pmf.c@if (!decrypted) {@if (0) {
pmf.c@(le16(b) != 6 && le16(b) != 7)@0
pmf.c@now - p->query_start < ANX_PMF_QUERY_PAUSE_MS@0
pmf.c@&& le16(b + 2) == p->trid@
pmf.c@b[1] == SA_QUERY_RESP && p->query@0
pmf.c@if (memcmp(f + 10, p->bssid, 6) != 0@if (0
pmf.c@(caps & RSNCAP_MFPR) || must ? -1 : 0@must ? -1 : 0
pmf.c@if (ok && (caps & RSNCAP_MFPC))@if (ok)
pmf.c@memcmp(r + o, bip, 4) != 0@0
pmf.c@case 7:         /* HT */@
pmf.c@if (*len < HDR + 4)@if (0)
pmf.c@out[1] = SA_QUERY_RESP;@
pmf.c@p->asked >= ANX_PMF_QUERY_TRIES@now - p->query_start >= 1024
pmf.c@len >= 2 + (size_t)e[1]; len@1; len
pmf.c@&& e[1] == 5 &&@&&
pmf.c@ && e[2] == TIMEOUT_COMEBACK@
wpa.c@return w->igtk_id == 4 || w->igtk_id == 5;@return 1;
wpa.c@memcpy(w->igtk_ipn, d + 8, 6);@
wpa.c@0x80, 0x00,                             /* cap@0x00, 0x00, /* cap
M
echo "pmf mutants: $n built, $([ $bad = 0 ] && echo all noticed || echo PROBLEMS)"
exit $bad
