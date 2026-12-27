#!/bin/bash
# mutants_ring.sh: each check of a place or an address that a Qualcomm card names (qwx.c, if_qwx_pci.c) taken out once;
# test/host/test_ring_qwx.c or test_mhi_qwx.c must notice every time. From run.sh: NOINC (the folder with the empty libkern.h)
cd "$(dirname "$0")/.." || exit 1
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT; t=$d/AnathemaWiFi
mkdir -p "$t/test"; cp -r include src "$t/"; cp -r test/host "$t/test/"; cp -r ../shared "$d/"
bad=0; n=0
try() {         # ring|mhi, FILE, WHAT, the text, what it becomes, which one of them (1)
	F=$4 T=$5 N=${6:-1} perl -0pe '$f = quotemeta $ENV{F}; $i = 0; s/$f/++$i == $ENV{N} ? $ENV{T} : $&/ge' "$2" > "$t/$2"
	cmp -s "$2" "$t/$2" && { echo "mutants_ring: '$4' is not in $2"; bad=1; return; }
	n=$((n + 1))
	clang -std=gnu11 -O1 -w -g -fsanitize=address,undefined -fno-sanitize=alignment -ffunction-sections -fdata-sections -I"$NOINC" -I"$t/src/qwx" \
		"$t/test/host/test_$1_qwx.c" -no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/m" || exit 1
	ASAN_OPTIONS=detect_leaks=0 timeout 100 "$t/m" > "$t/out" 2>&1; local rc=$?
	# an endless walk ends by the test's own alarm (142), which is what the check is there for; anything else has to say FAIL
	grep -q '^FAIL\|AddressSanitizer' "$t/out" || [ $rc = 142 ] || { echo "NOT caught: $3 (rc $rc)"; bad=1; }
	cp "$2" "$t/$2"
}
Q=src/qwx/qwx.c P=src/qwx/if_qwx_pci.c
try ring $Q 'a place outside the ring' 'if (at < srng->ring_size && at %' 'if (at %'
try ring $Q 'a place in the middle of an entry' 'at % srng->entry_size == 0' '1'
try ring $Q 'a place past what we wrote' '<=
	    (srng->u.src_ring.hp + srng->ring_size - before) % srng->ring_size' '<= srng->ring_size'
try ring $Q 'the place we wrote up to is refused' '<=
	    (srng->u.src_ring.hp' '<
	    (srng->u.src_ring.hp'
try ring $Q 'no news moves the place' '	return before;
}' '	return 0;
}'
try ring $Q 'a line for each of them' 'if (!(sc->hal.odd_places & (sc->hal.odd_places + 1)))' 'if (1)'
try ring $Q 'from the card, counted' 'hp = qwx_hal_srng_index(sc, srng, *srng->u.dst_ring.hp_addr,
		    srng->u.dst_ring.cached_hp);' 'hp = *srng->u.dst_ring.hp_addr;'
try ring $Q 'to the card, counted' 'tp = qwx_hal_srng_index(sc, srng, *(volatile uint32_t *)
		    srng->u.src_ring.tp_addr, srng->u.src_ring.cached_tp);' 'tp = *srng->u.src_ring.tp_addr;'
try ring $Q 'to the card, walked' 'srng->u.src_ring.cached_tp = qwx_hal_srng_index(sc, srng,
		    *(volatile uint32_t *)srng->u.src_ring.tp_addr,
		    srng->u.src_ring.cached_tp);' 'srng->u.src_ring.cached_tp = *srng->u.src_ring.tp_addr;'
try ring $Q 'from the card, walked' 'srng->u.dst_ring.cached_hp = qwx_hal_srng_index(sc, srng,
		    *(volatile uint32_t *)srng->u.dst_ring.hp_addr,
		    srng->u.dst_ring.cached_hp);' 'srng->u.dst_ring.cached_hp = *srng->u.dst_ring.hp_addr;'
try ring $Q 'any bank' 'if (bank >= DP_LINK_DESC_BANKS_MAX)' 'if (0)'
try ring $Q 'a bank without memory' 'b->mem == NULL || ' ''
try ring $Q 'past the bank' 'paddr - b->paddr >= b->size' '0'
try ring $Q 'in the middle of a descriptor' '(paddr - b->paddr) % HAL_LINK_DESC_SIZE' '0'
try ring $Q 'distance times 8' '(caddr_t)b->vaddr +' 'b->vaddr +'
try ring $Q 'an entry the card never wrote' 'if (!qwx_hal_srng_dst_next(sc, srng))
		return NULL;' 'if (srng->u.dst_ring.tp == srng->u.dst_ring.cached_hp)
		return NULL;'
try ring $Q 'entries counted that are none' 'if (!qwx_hal_srng_dst_next(sc, srng))
		return 0;' ''
try ring $Q 'a used entry isn'"'"'t marked' 'srng->ring_base_vaddr[at] = QWX_UNWRITTEN;
		if' 'if'
try ring $Q 'only the first word looked at' 'for (i = 0; i < srng->entry_size; i++)
		if (entry[i]' 'for (i = 0; i < 1; i++)
		if (entry[i]'
try ring $Q 'a lost entry holds the ring' 'n++;
		at +=' 'return 0;
		at +='
try ring $Q 'a lost entry passed, nothing said' 'if (n > 0 && !(sc->hal.passed' 'if (0 && !(sc->hal.passed'
try ring $Q 'a buffer by its number alone' ' ||
	    (rx_data->map->dm_segs[0].ds_addr & 0xffffffffffULL) != paddr' ''
try mhi $P 'control events: in the middle' 'if ((rp - base) % sizeof(*e))' 'if (0)' 1
try mhi $P 'data events: in the middle' 'if ((rp - base) % sizeof(*e))' 'if (0)' 2
try mhi $P 'messages: in the middle' '||
		    (rp - base) % sizeof(*e)) {' ') {'
try mhi $P 'a message never sent' 'if (xfer->m == NULL) {
				/*' 'if (0) {
				/*'
try mhi $P 'reads anywhere' '	if (!qwx_pci_inside(psc, addr))
		return 0xffffffff;' ''
try mhi $P 'writes anywhere' '	if (!qwx_pci_inside(psc, addr))
		return;' ''
try mhi $P 'a register between two' ' &&
	    (addr & 3) == 0' ''
try mhi $P 'a place near the end' '	    psc->sc_mapsize - off >= QWX_MHI_GROUP)' '	    1)'
for i in 1 2 3; do try mhi $P "the BHI place, unasked ($i)" 'qwx_mhi_offset(sc, MHI_BHI_OFFSET)' 'qwx_pci_read(sc, MHI_BHI_OFFSET)' $i; done
try mhi $P 'the BHIE place, unasked' 'qwx_mhi_offset(sc, MHI_BHIE_OFFSET)' 'qwx_pci_read(sc, MHI_BHIE_OFFSET)'
try mhi $P 'the doorbells, unasked' 'qwx_mhi_offset(sc, MHI_CHDBOFF)' 'qwx_pci_read(sc, MHI_CHDBOFF)'
try mhi $P 'the event doorbells, unasked' 'qwx_mhi_offset(sc, MHI_ERDBOFF)' 'qwx_pci_read(sc, MHI_ERDBOFF)'
echo "mutants_ring: $n tried, bad=$bad"
exit $bad
