#!/bin/bash
# mutants_bz.sh: one rule of the Bz transport taken away at a time; test/host/test_bz must notice each. From run.sh: OBJS, INC
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
bad=0; n=0
build() {
	clang -fsanitize=address,undefined -w -O1 -I"$t/src/iwl" -c "$t/src/iwl/iwl_devices.c" -o "$t/dev.o" &&
	clang++ -std=gnu++17 -O1 -w -fsanitize=address,undefined -fno-access-control -I"$INC" -I"$t/src/crypto" -I"$t/src/iwl" "$t/test/host/test_bz.cpp" \
	    "$t/dev.o" $(tr ' ' '\n' <<< "$OBJS" | grep -v iwl_devices) -o "$t/m"
}
run() { ASAN_OPTIONS=detect_leaks=0 timeout 120 "$t/m" > "$t/out" 2>&1; }
try() {         # FILE, the text, what it becomes, [which occurrence]
	local k=${4:-1} rc
	F=$2 T=$3 K=$k perl -0pe 'BEGIN { $f = $ENV{F}; $t = $ENV{T}; $k = $ENV{K} } $i = -1; while ($k--) { $i = index($_, $f, $i + 1); last if $i < 0 } $i >= 0 or die "not there\n"; substr($_, $i, length $f) = $t' "$1" > "$t/$1" ||
	    { echo "mutants_bz: '$2' ($k) is not in $1"; bad=1; cp "$1" "$t/$1"; return; }
	n=$((n + 1))
	if ! build; then echo "does not build: '$2' ($k)"; bad=1
	else run; rc=$?
		if [ $rc = 0 ]; then echo "NOT caught: '$2' ($k)"; bad=1
		elif [ $rc = 124 ]; then echo "only a time-out: '$2' ($k)"; bad=1; fi
		[ -z "${SHOW:-}" ] || echo "'$(head -1 <<< "$2")': $(tail -1 "$t/out" | cut -c1-150)"
	fi
	cp "$1" "$t/$1"
}
build && run || { echo "mutants_bz: test_bz fails without a mutant"; exit 1; }
I=src/iwl/IwlBackend.cpp G=src/iwl/gen3/IwlGen3.inc H=src/iwl/gen3/iwl_gen3.h D=src/iwl/iwl_devices.c
B='if (bz)' N='if (false)'
for k in 1 2 3 4 5 6 7; do try $I "$B" "$N" $k; done            # each register that moved: old way instead
try $I '(bz ? MSIX_HW_INT_CAUSES_REG_SW_ERR_BZ |' '(false ? MSIX_HW_INT_CAUSES_REG_SW_ERR_BZ |'
try $I '~(bz ? CSR_GP_CNTRL_REG_FLAG_MAC_INIT :' '~(false ? CSR_GP_CNTRL_REG_FLAG_MAC_INIT :'
try $I '~(bz ? CSR_GP_CNTRL_REG_FLAG_BZ_MAC_ACCESS_REQ :' '~(false ? CSR_GP_CNTRL_REG_FLAG_BZ_MAC_ACCESS_REQ :'
try $I 'bz ? CSR_MAC_ADDR_BASE_BZ - CSR_MAC_ADDR0_OTP : 0' '0'
try $I '(!bz || m[0] || m[1] || m[2] || m[3])' 'true'
try $I $'	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BZ_SW_RESET);\n		IOSleep(20);' $'	setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_BZ_SW_RESET);\n		IOSleep(6);'
for k in 1 2 3; do try $G "$B" "$N" $k; done
try $G '(bz ? ((iwl_rx_completion_desc_bz *)' '(false ? ((iwl_rx_completion_desc_bz *)'
try $G 'if (bz && bzPowerLost())' 'if (false)'
try $G '== CNVI_AUX_MISC_CHIP_PROD_TYPE_BZ_U && !step' '== 0 && !step'
try $G 'type != IWL_MAC_TYPE_BZ && type != IWL_MAC_TYPE_BZ_W' 'type != IWL_MAC_TYPE_BZ_W'
try $H 'IWL_BIT(21)' 'IWL_BIT(22)'
try $H 'CSR_MAC_ADDR_BASE_BZ            0x030' 'CSR_MAC_ADDR_BASE_BZ            0x034'
try $D 'mac = "gl";' 'mac = "bz";'
try $D 'if (rf != IWL_RF_TYPE_FM ||' 'if (rf == IWL_RF_TYPE_FM ||'
try $I 'bz ? bzAcFifoMask(ac) : acFifoMask(ac)' 'acFifoMask(ac)'
try src/iwl/gen3/IwlMld.inc 'fifos_mask = txFifoMask(i);' 'fifos_mask = acFifoMask(i);'
try $I 'uint32_t total = 4 + cmdLen + hdrLen + pad' 'uint32_t total = 4 + cmdLen + hdrLen + 0 * pad'
try $I '(hdrLen / 2) << TX_CMD_OFFLD_MH_SIZE' '(hdrLen / 4) << TX_CMD_OFFLD_MH_SIZE'
try $I 'pad ? (1u << TX_CMD_OFFLD_PAD) : 0' '0'
try $G 't.offload_assist = g2.offload_assist;' ''
try src/iwl/iwl_api.h 'return a->n_channels <= (n - a->channels) / 4;' 'return true;'
try src/iwl/iwl_api.h 'if (ver == 8) {' 'if (false) {'
try $I '|| !a.n_channels)' ')'
try $I $'		ownChannelMap();\n' ''
try $I 'memcpy(chFlags, nvmFlags, sizeof chFlags);' 'LOG("x"); memcpy(chFlags, nvmFlags, sizeof chFlags);'
try $G 'memcpy(fwSec[i].va, fw.rt[i].data, fw.rt[i].len);' 'if (!alive && !fwSec[i].va[0]) memcpy(fwSec[i].va, fw.rt[i].data, fw.rt[i].len);'
try $G 'for (unsigned i = 0; i < fw.n_paging; i++) ps->virtual_img[i] = fwSec[s++].pa;' ''
for k in 1 2 3; do try $I 'bzero(&phy, sizeof phy);' 'memset(&phy, 0x55, sizeof phy);' $k; done
try $I '|| !on) {' '&& !on) {'
try $I 'if (d->flags & IWL_DEV_BZ) {' 'if (false) {'
echo "mutants_bz: $n tried"; exit $bad
