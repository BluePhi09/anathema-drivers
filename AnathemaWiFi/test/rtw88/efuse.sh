#!/bin/bash
# efuse.sh: linux/efuse.c over the registers it uses (test_efuse.c), then each of its rules taken out once: the test must notice
cd "$(dirname "$0")/../.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; E=src/rtw88/linux/efuse.c; bad=0; n=0
build() {	# DIRECTORY of src and test
	(cd "$1" && nice -n 39 clang -DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function \
		-fno-strict-aliasing -w -include src/rtw88/rtw88_80211.h -Isrc/rtw88/include -Isrc/rtw89/include -ffunction-sections -no-pie \
		-Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all test/rtw88/test_efuse.c -o "$d/t")
}
build . && ASAN_OPTIONS=detect_leaks=0 "$d/t" || exit 1
cp -r src test "$d/"
try() {		# WHAT, the text, what it becomes
	grep -qF -- "$2" $E || { echo "rtw88 fuses: '$2' is not in $E"; bad=1; return; }
	F=$2 T=$3 perl -pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T} } $i = index($_, $f); substr($_, $i, length $f) = $t if $i >= 0 && !$d++' $E > "$d/$E"
	n=$((n + 1)); build "$d" || { echo "does not build: $1"; bad=1; return; }
	! ASAN_OPTIONS=detect_leaks=0 timeout 100 "$d/t" > /dev/null 2>&1 || { echo "NOT caught: $1"; bad=1; }
}
try 'the flag goes back as it was read' '(~(BIT_EF_FLAG | BITS_EF_ADDR' '(~(BITS_EF_ADDR'
try 'the bits between are made up' '*other = ctl & EFUSE_CTL_OTHER;' '*other = 0;'
try 'all ones are taken for the command register' 'if (ctl == ~0u || again == ~0u || (ctl ^ again) & EFUSE_CTL_OTHER)' 'if ((ctl ^ again) & EFUSE_CTL_OTHER)'
try 'the command register is believed at once' '(ctl ^ again) & EFUSE_CTL_OTHER' '0'
try 'all ones are taken for the voltage register' 'if (val == ~0u || again == ~0u || (u8)' 'if ((u8)'
try 'the voltage register is believed at once' '(u8)((val ^ again) >> byte * 8)' '0'
try 'the voltage stays on' 'if (val & on)' 'if (0)'
try 'the voltage is written when it is off' 'if (val & on)' 'if (1)'
try 'the bank register is believed at once' 'if (val == ~0u || val != again)' 'if (0)'
try 'the bank stays as it is' '!= RTW_EFUSE_BANK_WIFI)' '== 7)'
try 'the 8822C has its voltage where the others have it' 'rtwdev->chip->id == RTW_CHIP_TYPE_8822C' 'false'
try 'a map is read though the voltage was not seen off' 'ret = rtw_efuse_ldo25_off(rtwdev);' 'ret = 0;'
try 'write access stays after a failure' 'out:	/* ANX: after a failure too */' 'out: if (ret) return ret;'
[ $bad = 0 ] && echo "rtw88 fuses: $n of $n mutants caught"
exit $bad
