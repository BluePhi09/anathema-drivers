/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The AX210 generation in the Intel backend: Ty (AX210) and So (AX211; AX201/AX203/AX101 of 12th-generation and
 * later platforms) MACs. IwlBackend.cpp includes this file once, inside its namespace; the methods are declared in
 * the class's gen3 block and used where the code branches on `gen3`. What is here:
 *  - the boot: context info v2, the peripheral scratch with the firmware sections and the receive ring, the image
 *    loader (IML) the firmware file carries, then the boot bit and CPU_INIT_RUN at the UMAC's peripheral offset;
 *  - the PNVM: after ALIVE, the card's section of iwlwifi-*.pnvm by the SKU id ALIVE carries, a doorbell, and
 *    PNVM_INIT_COMPLETE;
 *  - the receive ring formats (transfer and completion descriptors), TX_CMD v10, the stop handshake.
 * Sequences and register use follow Linux 7.3.8 iwlwifi pcie/ctxt-info-v2.c, pcie/gen1_2/{trans-gen2,rx,tx-gen2}.c
 * and fw/pnvm.c (GPL-2.0 OR BSD-3-Clause, used under BSD-3-Clause: terms in iwl_api.h) and OpenBSD's if_iwx.c
 * (ISC/BSD); the code is written for this backend.
 *
 * Copyright (c) 2026 the Anathema project. Parts Copyright (C) 2018-2025 Intel Corporation.
 */

/* ---- receive ring formats ------------------------------------------------------------------------------- */

/* give the device buffer `vid` (1..N) at ring position `slot` */
void IwlBackend::rxPut(uint32_t slot, uint32_t vid)
{
	uint64_t pa = rxBufs.pa + (uint64_t)(vid - 1) * kRbSize;
	if (gen3) {
		iwl_rx_transfer_desc *d = (iwl_rx_transfer_desc *)rxFree.va + slot;
		d->rbid = (uint16_t)vid;
		d->addr = pa;
	} else {
		((uint64_t *)rxFree.va)[slot] = pa | vid;
	}
	rxGiven[slot] = (uint16_t)vid;
	/* "nothing here": rxTake() sees by it whether the device has filled the buffer since */
	*(volatile uint32_t *)(rxBufs.va + (size_t)(vid - 1) * kRbSize) = FH_RSCSR_FRAME_INVALID;
}

/* the receive ring as it is before a start: nothing filled, every buffer in its place */
void IwlBackend::rxFill()
{
	bzero(rxUsed.va, rxUsed.len);
	bzero(rxStatus.va, rxStatus.len);
	rxRead = rxWrite = rxOdd = 0;
	for (uint32_t i = 0; i < kRxQueueSize; i++)
		rxPut(i, i + 1);                /* vid 1..N */
}

/* the buffer the device filled at ring position `slot` */
uint32_t IwlBackend::rxVid(uint32_t slot) const
{
	if (bz)
		return ((iwl_rx_completion_desc_bz *)rxUsed.va)[slot].rbid & 0xfff;
	if (gen3)
		return ((iwl_rx_completion_desc *)rxUsed.va)[slot].rbid & 0xfff;
	return ((uint32_t *)rxUsed.va)[slot] & 0xfff;
}

/* which buffer to read for ring position `slot`. The device takes them in the order they were handed over and says at each
 * position which one it was. If it says another one, only a buffer that has been filled, while ours is still empty, is
 * believed (it finished them in another order), and the two change places in our books. Anything else is nonsense, and
 * believing it, or guessing, would hand one buffer over twice and lose another for good: two frames then land on top of each
 * other in every round of the ring, until the next start */
uint32_t IwlBackend::rxTake(uint32_t slot)
{
	uint32_t mine = rxGiven[slot], said = rxVid(slot);
	if (said == mine)
		return mine;
	if (said && said <= kRxQueueSize && !rxFilled(mine) && rxFilled(said))
		for (uint32_t s = slot + 1; (s ^ rxWrite) & (kRxQueueSize - 1); s++) {
			uint16_t &at = rxGiven[s & (kRxQueueSize - 1)];
			if (at != said)
				continue;
			at = (uint16_t)mine;
			return said;
		}
	rxOdd++;
	if (!(rxOdd & (rxOdd - 1)))
		LOG("rx: the card names buffer %u in place %u, it was given %u there (%u times so far)", said, slot, mine, rxOdd);
	return mine;
}

/* whether to stop looking for packets in the buffer at ring position `slot`, at byte `off`. A buffer of this
 * generation holds one packet (Linux rx.c breaks after the first, iwx likewise): what follows is whatever an earlier,
 * longer packet left there, and since a neighbour chooses the bytes of the frames he sends, it could read as a packet
 * from the firmware, a "decrypted" data frame included. A packet that spans buffers (nothing we ask for does) is
 * dropped whole: its second buffer does not begin with a packet. */
bool IwlBackend::gen3RxSkip(uint32_t slot, uint32_t off)
{
	if (off)
		return true;
	bool more = (bz ? ((iwl_rx_completion_desc_bz *)rxUsed.va)[slot].flags :
	    ((iwl_rx_completion_desc *)rxUsed.va)[slot].flags) & IWL_RX_CD_FLAGS_FRAGMENTED;
	bool skip = more || rxJoined;
	rxJoined = more;
	if (skip) {
		stats.rxDropped++;
		stats.dropPieces++;
	}
	return skip;
}

/* ---- transmit ------------------------------------------------------------------------------------------- */

/* the TX command fields in the v10 layout (from the 22000 one sendFrame fills) */
void IwlBackend::gen3PutTxCmd(uint8_t *at, const iwl_tx_cmd_gen2 &g2)
{
	iwl_tx_cmd_gen3 t;
	bzero(&t, sizeof t);
	t.len = g2.len;
	t.flags = (uint16_t)g2.flags;
	t.offload_assist = g2.offload_assist;
	t.rate_n_flags = g2.rate_n_flags;
	memcpy(at, &t, sizeof t);
}

/* ---- boot ------------------------------------------------------------------------------------------------ */

/* one 4 KiB-aligned DMA block per firmware section, kept for the life of the backend and filled anew at every start: the
 * paging sections are the firmware's own memory, it writes to them. A real AX201 started once and never again on what
 * the first run had left there (SW_ERR before ALIVE) */
bool IwlBackend::allocFwSections()
{
	for (unsigned i = nFwSec; i < fw.n_rt; i++) {
		if (!allocDma(fwSec[i], fw.rt[i].len)) {
			LOG("cannot allocate %u bytes for firmware section %u", fw.rt[i].len, i);
			return false;
		}
		nFwSec++;
	}
	for (unsigned i = 0; i < nFwSec; i++)
		memcpy(fwSec[i].va, fw.rt[i].data, fw.rt[i].len);
	return true;
}

/* iwl_pcie_ctxt_info_v2_alloc + iwl_pcie_ctxt_info_v2_kick + iwl_pcie_set_ltr + CPU_INIT_RUN. transInit() has reset
 * the device, set up MSI-X and filled the receive ring. */
bool IwlBackend::gen3LoadFirmware()
{
	if (!fw.iml || !fw.iml_len) {
		LOG("firmware %s has no image loader (IML): not an AX210-generation file", fwName);
		return false;
	}
	if ((!prphScratch.va && !allocDma(prphScratch, sizeof(iwl_prph_scratch))) ||
	    (!prphInfo.va && !allocDma(prphInfo, 4096)) ||
	    (!ctxt.va && !allocDma(ctxt, sizeof(iwl_context_info_v2))) ||
	    (!iml.va && !allocDma(iml, fw.iml_len)) || !allocFwSections())
		return false;
	iwl_prph_scratch *ps = (iwl_prph_scratch *)prphScratch.va;
	iwl_context_info_v2 *ci = (iwl_context_info_v2 *)ctxt.va;
	bzero(ps, sizeof *ps);
	bzero(prphInfo.va, prphInfo.len);
	bzero(ci, sizeof *ci);
	ps->ctrl_cfg.version.mac_id = (uint16_t)hwRev;
	ps->ctrl_cfg.version.size = (uint16_t)(sizeof *ps / 4);
	/* responses go to the receive ring (message transfer ring mode), command TFDs are the 256-byte ones */
	ps->ctrl_cfg.control.control_flags = IWL_PRPH_SCRATCH_RB_SIZE_4K | IWL_PRPH_SCRATCH_MTR_MODE |
	    IWL_PRPH_MTR_FORMAT_256B | ((dev->flags & IWL_DEV_IMR) ? IWL_PRPH_SCRATCH_IMR_DEBUG_EN : 0);
	ps->ctrl_cfg.rbd_cfg.free_rbd_addr = rxFree.pa;
	unsigned s = 0;
	for (unsigned i = 0; i < fw.n_lmac; i++) ps->lmac_img[i] = fwSec[s++].pa;
	for (unsigned i = 0; i < fw.n_umac; i++) ps->umac_img[i] = fwSec[s++].pa;
	for (unsigned i = 0; i < fw.n_paging; i++) ps->virtual_img[i] = fwSec[s++].pa;

	ci->prph_info_base_addr = prphInfo.pa;
	ci->prph_scratch_base_addr = prphScratch.pa;
	ci->prph_scratch_size = sizeof *ps;
	ci->cr_head_idx_arr_base_addr = rxStatus.pa;
	ci->tr_tail_idx_arr_base_addr = prphInfo.pa + IWL_GEN3_PRPH_INFO_TR_TAIL;
	ci->cr_tail_idx_arr_base_addr = prphInfo.pa + IWL_GEN3_PRPH_INFO_CR_TAIL;
	ci->mtr_base_addr = cmdTfd.pa;
	ci->mcr_base_addr = rxUsed.pa;
	ci->mtr_size = (uint16_t)(__builtin_ctz(cmdQueueSize) - 3);    /* TFD_QUEUE_CB_SIZE */
	ci->mcr_size = (uint16_t)__builtin_ctz(kRxQueueSize);          /* RX_QUEUE_CB_SIZE */
	memcpy(iml.va, fw.iml, fw.iml_len);

	alive = false;
	imlDone = resetDone = rxJoined = false;
	skuId[0] = skuId[1] = skuId[2] = 0;
	__sync_synchronize();
	wr(CSR_CTXT_INFO_ADDR, (uint32_t)ctxt.pa);
	wr(CSR_CTXT_INFO_ADDR + 4, (uint32_t)(ctxt.pa >> 32));
	wr(CSR_IML_DATA_ADDR, (uint32_t)iml.pa);
	wr(CSR_IML_DATA_ADDR + 4, (uint32_t)(iml.pa >> 32));
	wr(CSR_IML_SIZE_ADDR, fw.iml_len);
	setBit(CSR_CTXT_INFO_BOOT_CTRL, CSR_AUTO_FUNC_BOOT_ENA);
	if (bz) {
		/* the ROM sets its LTR right here, and it is started by a bit of its own; the scratch word tells later
		 * whether the card lost its power (iwl_trans_pcie_gen2_start_fw) */
		wr(CSR_FUNC_SCRATCH, CSR_FUNC_SCRATCH_INIT_VALUE);
		setBit(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_ROM_START);
		rxWrite = kRxQueueSize - 8;
		rxKick();
		return true;
	}
	if (!dev->integrated)
		setLtr();
	else
		wr(CSR_MSIX_HW_INT_CAUSES_AD, MSIX_HW_INT_CAUSES_REG_IML);
	wrUmacPrph(UREG_CPU_INIT_RUN, 1);
	if (dev->integrated) {
		/* a CNVi of this generation may not get its boot-time LTR right and can stall the load, and the host
		 * cannot set it (iwl_pcie_spin_for_iml): keep the CPU and the device busy until the image loader is
		 * done, in practice 20 to 30 ms; a miss is not fatal, ALIVE then decides */
		uint64_t end = nowMs() + 100;
		uint32_t loops = 0;
		while (!imlDone && nowMs() < end) {
			if (rd(CSR_MSIX_HW_INT_CAUSES_AD) & MSIX_HW_INT_CAUSES_REG_IML)
				imlDone = true;
			(void)rd(CSR_LTR_LAST_MSG);
			loops++;
		}
		if (!imlDone)
			LOG("the image loader did not report in 100 ms (%u polls)", loops);
	}
	/* the receive buffers: the same free-buffer write index register as on the 22000 family */
	rxWrite = kRxQueueSize - 8;
	rxKick();
	return true;
}

/* iwl_pnvm_load: after ALIVE, hand the firmware this card's platform NVM and wait until it has taken it. A card
 * without a SKU id needs none; without a matching section (or for an HR radio, which has no PNVM file) the doorbell
 * is rung all the same and the firmware goes on with what it has. */
int IwlBackend::gen3LoadPnvm()
{
	iwl_prph_scratch *ps = (iwl_prph_scratch *)prphScratch.va;
	if (!skuId[0] && !skuId[1] && !skuId[2]) {
		LOG("PNVM: the card reports no SKU id, none needed");
		return kWiFiOK;
	}
	if (pnvmName[0] && !pnvmTotal) {
		const uint8_t *img = nullptr;
		size_t imgLen = 0;
		iwlFile(pnvmName, &img, &imgLen);
		iwl_pnvm *p = img ? (iwl_pnvm *)IOMalloc(sizeof(iwl_pnvm)) : nullptr;
		if (!img)
			LOG("PNVM: no %s: the firmware goes on without it", pnvmName);
		int r = p ? iwl_pnvm_find(img, imgLen, skuId, (uint16_t)IWL_HW_REV_TYPE(hwRev),
		    (uint16_t)IWL_HW_RFID_TYPE(rfId), p) : IWL_PNVM_NONE;
		if (p && r != IWL_PNVM_OK)
			LOG("PNVM: no section in %s for SKU 0x%x 0x%x 0x%x (%d)", pnvmName, skuId[0], skuId[1], skuId[2], r);
		if (r == IWL_PNVM_OK) {
			/* firmware with IWL_UCODE_TLV_CAPA_FRAGMENTED_PNVM_IMG takes the payloads one by one through an
			 * array of addresses; the others (-77) want them back to back */
			pnvmFragmented = fw.capa[IWL_UCODE_TLV_CAPA_FRAGMENTED_PNVM_IMG / 32] &
			    (1u << (IWL_UCODE_TLV_CAPA_FRAGMENTED_PNVM_IMG % 32));
			bool ok = true;
			if (pnvmFragmented) {
				ok = allocDma(pnvmDesc, IWL_PNVM_MAX_SEGS * 8);
				for (unsigned i = 0; ok && i < p->n; i++) {
					ok = allocDma(pnvmSeg[i], p->seg[i].len);
					if (ok) {
						memcpy(pnvmSeg[i].va, p->seg[i].data, p->seg[i].len);
						((uint64_t *)pnvmDesc.va)[i] = pnvmSeg[i].pa;
					}
				}
			} else if ((ok = allocDma(pnvmBuf, p->total))) {
				uint32_t o = 0;
				for (unsigned i = 0; i < p->n; i++) {
					memcpy(pnvmBuf.va + o, p->seg[i].data, p->seg[i].len);
					o += p->seg[i].len;
				}
			}
			if (ok) {
				pnvmTotal = p->total;
				LOG("PNVM %s version %08x: %u segments, %u bytes for SKU 0x%x", pnvmName, p->version, p->n,
				    p->total, skuId[0]);
			} else {
				LOG("PNVM: no DMA memory for %u bytes", p->total);
				pnvmTotal = 0;
			}
		}
		if (p)
			IOFree(p, sizeof(iwl_pnvm));
	}
	if (pnvmTotal) {
		ps->ctrl_cfg.pnvm_cfg.pnvm_base_addr = pnvmFragmented ? pnvmDesc.pa : pnvmBuf.pa;
		ps->ctrl_cfg.pnvm_cfg.pnvm_size = pnvmTotal;
		__sync_synchronize();
	}
	IOLockLock(evLock);
	events &= ~EV_PNVM_DONE;
	IOLockUnlock(evLock);
	wrUmacPrph(UREG_DOORBELL_TO_ISR6, UREG_DOORBELL_TO_ISR6_PNVM);
	if (!(waitEvents(EV_PNVM_DONE | EV_FW_ERROR, 2000) & EV_PNVM_DONE)) {
		LOG("the firmware did not confirm the PNVM");
		return kWiFiErrIO;
	}
	return kWiFiOK;
}

/* the lower half of the scratch word is ours until the power goes (iwl_pci_resume); all ones: the card is gone */
bool IwlBackend::bzPowerLost() const
{
	uint32_t v = rd(CSR_FUNC_SCRATCH);
	return !(v & CSR_FUNC_SCRATCH_POWER_OFF_MASK) || v == 0xffffffff;
}

/* get_crf_id: CSR_HW_REV does not have the step of the chipset's own MACs, the CNVi's register has it. Bz-W, and Bz-U
 * where it says A, take what is made for B */
void IwlBackend::bzStep()
{
	const uint32_t type = IWL_HW_REV_TYPE(hwRev);
	uint32_t step = 1;
	if (type != IWL_MAC_TYPE_BZ && type != IWL_MAC_TYPE_BZ_W)
		return;                         /* a card has its own */
	if (type == IWL_MAC_TYPE_BZ) {
		wrUmacPrph(WFPM_CTRL_REG, rdPrph(WFPM_CTRL_REG + IWL_GEN3_UMAC_PRPH_OFFSET) |
		    WFPM_AUX_CTL_AUX_IF_MAC_OWNER_MSK);
		uint32_t cnv = rdPrph(CNVI_AUX_MISC_CHIP);
		step = CNVI_AUX_MISC_CHIP_MAC_STEP(cnv);
		if (CNVI_AUX_MISC_CHIP_PROD_TYPE(cnv) == CNVI_AUX_MISC_CHIP_PROD_TYPE_BZ_U && !step)
			step = 1;
	}
	hwRev |= step;
}

/* get_crf_id + map_crf_id: CSR_HW_RF_ID as it would read if the card's OTP had it, from the radio module's own
 * version register; 0 when that says nothing we know. The MAC has to own the auxiliary interface first. */
uint32_t IwlBackend::crfRfId()
{
	const uint32_t off = gen3 ? IWL_GEN3_UMAC_PRPH_OFFSET : 0;
	wrUmacPrph(WFPM_CTRL_REG, rdPrph(WFPM_CTRL_REG + off) | WFPM_AUX_CTL_AUX_IF_MAC_OWNER_MSK);
	uint32_t crf = rdPrph(gen3 ? SD_REG_VER_GEN2 : SD_REG_VER), cfg = rdPrph(WFPM_OTP_CFG1_ADDR + off), type;
	switch (REG_CRF_ID_TYPE(crf)) {
	case REG_CRF_ID_TYPE_GF: type = IWL_RF_TYPE_GF; break;
	case REG_CRF_ID_TYPE_FM: type = IWL_RF_TYPE_FM; break;
	case REG_CRF_ID_TYPE_HR_NONE_CDB_1X1: type = IWL_RF_TYPE_HR1; break;
	case REG_CRF_ID_TYPE_HR_NONE_CDB:
	case REG_CRF_ID_TYPE_HR_CDB: type = IWL_RF_TYPE_HR2; break;
	case REG_CRF_ID_TYPE_JF_1: type = 0x108; break;         /* with a 22000 or 9000 MAC; no firmware here for a newer one */
	case REG_CRF_ID_TYPE_JF_2: type = 0x105; break;
	default:
		LOG("the OTP has no RF type and the radio's id 0x%08x is none we know", crf);
		return 0;
	}
	uint32_t id = type << 12 | REG_CRF_ID_STEP(crf) << 8;
	if (WFPM_OTP_CFG1_IS_CDB(cfg) || REG_CRF_ID_SLAVE(crf))
		id |= IWL_BIT(28);
	LOG("the OTP has no RF type: 0x%08x from the radio's own id 0x%08x", id, crf);
	return id;
}

/* iwl_trans_pcie_fw_reset_handshake: let the running firmware come to rest before the device reset */
void IwlBackend::gen3StopHandshake()
{
	if (!alive || fwDead)
		return;
	if (bz && bzPowerLost()) {
		LOG("the card lost its power: nobody there to tell of the stop");
		return;
	}
	resetDone = false;
	if (bz)
		wr(CSR_DOORBELL_VECTOR, UREG_DOORBELL_TO_ISR6_RESET_HANDSHAKE);
	else
		wrUmacPrph(UREG_DOORBELL_TO_ISR6, UREG_DOORBELL_TO_ISR6_RESET_HANDSHAKE);
	for (int i = 0; i < 200 && !resetDone; i++) {
		if (rd(CSR_MSIX_HW_INT_CAUSES_AD) & MSIX_HW_INT_CAUSES_REG_RESET_DONE) {
			resetDone = true;
			break;
		}
		IOSleep(1);
	}
	if (!resetDone)
		LOG("the firmware did not acknowledge the stop");
}
