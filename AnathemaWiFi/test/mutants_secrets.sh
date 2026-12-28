#!/bin/bash
# mutants_secrets.sh DEF DIR OBJECT...: each place that wipes a password or key taken out once in one maker's driver (DEF, DIR as
# for test_keynum.cpp); test/host/test_secrets must notice every time. FLAGS, LINK: Realtek's
cd "$(dirname "$0")/.." || exit 1
def=$1 dir=$2; shift 2
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host test/rtw89 "$t/test/"; cp -r ../shared "$d/"
sh "$t/test/host/forward.sh" "$d/inc"; F=$(ls src/$dir/*Backend.cpp); bad=0; n=0
try() {         # WHAT, the line taken out
	grep -qF -- "$2" "$F" || { echo "mutants_secrets: '$2' is not in $F"; bad=1; return; }
	T=$2 perl -0777 -pe 'BEGIN { $f = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = "" if $i >= 0' "$F" > "$t/$F"
	cmp -s "$F" "$t/$F" && { echo "mutants_secrets: nothing taken out: $1"; bad=1; }     # (grep looks at single lines)
	n=$((n + 1))
	if ! clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -D$def -I"$d/inc" $FLAGS -I"$t/src/crypto" -I"$t/src/iwl" -I"$t/src/$dir" "$t/test/host/test_secrets.cpp" "${@:3}" $LINK -o "$t/m"; then echo "does not compile: $1"; bad=1
	elif ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0 timeout 100 "$t/m" > /dev/null 2>&1; then echo "NOT caught, $def: $1"; bad=1; fi
	cp "$F" "$t/$F"
}
try 'the request keeps it' '		dropSecret();
' "$@"
try 'the stack keeps it' 'anxWipe(&jp, sizeof jp);' "$@"
try 'a failed join keeps the key' '			if (e)
				anxWipe(&wpa, sizeof wpa);' "$@"
down='	if (state == kLinkDown)
		anxWipe(&wpa, sizeof wpa);'
[ $def = QUALCOMM ] && down="anxWipe(&wpa, sizeof wpa);      /* the network's key is not kept: a join brings its own */"       # the if has more lines there
try 'the key outlives the link' "$down" "$@"
# WPA3 (Intel so far): what the making of the password element leaves on the stack, one file's wiping at a time
c_file() {      # WHAT "FILE..." OBJECT...
	local w=$1 fs=$2 o=() m=() x f; shift 2
	for x; do for f in $fs; do [ "${x%"$(basename $f)".o}" = "$x" ] || continue 2; done; o+=("$x"); done
	n=$((n + 1))
	for f in $fs; do
		grep -q 'explicit_bzero(' "$f" && sed 's/explicit_bzero(/(void)(/' "$f" > "$t/$f"
		clang -w -g -fsanitize=address,undefined -I"$t/include" -I"$t/test" -I"$t/src/crypto" -c "$t/$f" -o "$t/$(basename $f).o"; m+=("$t/$(basename $f).o")
		cp "$f" "$t/$f"
	done
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -D$def -I"$d/inc" -Isrc/crypto -Isrc/iwl test/host/test_secrets.cpp "${o[@]}" "${m[@]}" -o "$t/m" || { echo "does not compile: $w"; bad=1; return; }
	if ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0 timeout 100 "$t/m" > /dev/null 2>&1; then echo "NOT caught, $def: $w"; bad=1; fi
}
if [ $def = INTEL ]; then
	c_file "the network's element stays on the stack" src/wpa/sae.c "$@"
	c_file 'the hash keeps the password' "src/wpa/sae.c src/crypto/sha2.c src/crypto/hmac.c" "$@"
fi
[ $bad = 0 ] && echo "mutants_secrets, $def: $n of $n caught"
exit $bad
