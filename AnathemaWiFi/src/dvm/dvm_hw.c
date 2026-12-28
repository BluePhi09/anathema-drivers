/*-
 * Copyright (c) 2007-2010 Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * dvm_hw.c: the hardware layer of Intel's 2011/2012 Wi-Fi cards, from OpenBSD's iwn(4) (sys/dev/pci/if_iwn.c,
 * if_iwn.c,v 1.264 2025/02/04 09:15:04 stsp Exp). Changed for this driver: memory, waiting, printing and what touched
 * net80211; only the chip families we drive are left; everything between "from here on" and the end is rewritten.
 * No interrupt handler: dvm_drv.c calls dvm_look().
 */


#include "dvm/dvm_hw.h"

#define DELAY(us) rtw_os_delay_us(us)
#define dvm_log(sc, ...) rtw_os_log("dvm: " __VA_ARGS__)
#define nitems(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define MAX(a, b) max_t(int, a, b)
#define MIN(a, b) min_t(u32, a, b)
#define IEEE80211_ADDR_COPY(d, s) memcpy(d, s, 6)
#define IEEE80211_DUR_TU 1024
#define ENOTSUP EOPNOTSUPP
#define PCI_PCIE_LCSR 0x10
#define PCI_PCIE_LCSR_ASPM_L0S 1
#define PCI_PCIE_LCSR_ASPM_L1 2
#define DVM_CMD_LEN 256			/* struct iwn_tx_cmd is 140 */
#define DVM_RX_ALIGN 64			/* a packet begins at a multiple of it (as in OpenBSD's iwm: IWM_FH_RSCSR_FRAME_ALIGN) */
#define DVM_RX_PER (DVM_RX_CHUNK / IWN_RBUF_SIZE)
static const uint8_t etherbroadcastaddr[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static uint32_t
pci_conf_read(struct iwn_softc *sc, int off)
{
	return rtw_os_cfg_read(sc->os, off, 4);
}

struct iwn_tx_cmd *
dvm_tx_cmd(struct iwn_tx_ring *ring, int idx)
{
	return (void *)((u8 *)ring->cmd_dma[idx >> 7].vaddr + (idx & 127) * DVM_CMD_LEN);
}

static const struct iwn_rx_desc *
dvm_rx_buf(struct iwn_softc *sc, int i)
{
	return (void *)((u8 *)sc->rxq.buf_dma[i / DVM_RX_PER].vaddr + (i % DVM_RX_PER) * IWN_RBUF_SIZE);
}

/*
 * Length 0 at every place a packet can begin = nothing in the buffer: an index that was once read wrong must not bring old frames and answers
 * a second time, and what a long frame left behind must not look like a packet after a short one.
 */
static void
dvm_rx_empty(struct iwn_softc *sc, int i)
{
	u8 *b = (u8 *)(uintptr_t)dvm_rx_buf(sc, i);
	int at;

	for (at = 0; at < IWN_RBUF_SIZE; at += DVM_RX_ALIGN)
		WRITE_ONCE(*(u32 *)(b + at), 0);
}

static void iwn_prph_write(struct iwn_softc *sc, uint32_t addr, uint32_t data);
static void iwn_prph_setbits(struct iwn_softc *sc, uint32_t addr, uint32_t mask);
static void iwn_prph_clrbits(struct iwn_softc *sc, uint32_t addr, uint32_t mask);
static uint32_t iwn_mem_read(struct iwn_softc *sc, uint32_t addr);
static void iwn_mem_write(struct iwn_softc *sc, uint32_t addr, uint32_t data);
static void iwn_mem_write_2(struct iwn_softc *sc, uint32_t addr, uint16_t data);
static void iwn_mem_read_region_4(struct iwn_softc *sc, uint32_t addr, uint32_t *data, int count);
static void iwn_mem_set_region_4(struct iwn_softc *sc, uint32_t addr, uint32_t val, int count);
static int iwn_eeprom_lock(struct iwn_softc *sc);
static void iwn_eeprom_unlock(struct iwn_softc *sc);
static int iwn_init_otprom(struct iwn_softc *sc);
static int iwn_read_prom_data(struct iwn_softc *sc, uint32_t addr, void *data, int count);
static void iwn_reset_rx_ring(struct iwn_softc *sc, struct iwn_rx_ring *ring);
static void iwn5000_ict_reset(struct iwn_softc *sc);
static void iwn5000_read_eeprom(struct iwn_softc *sc);
static void iwn_read_eeprom_channels(struct iwn_softc *sc, int n, uint32_t addr);
static void iwn_read_eeprom_enhinfo(struct iwn_softc *sc);
static int iwn_read_eeprom(struct iwn_softc *sc);
static void iwn_wakeup_intr(struct iwn_softc *sc);
static void iwn_fatal_intr(struct iwn_softc *sc);
static int iwn_add_broadcast_node(struct iwn_softc *sc, int async, int ridx);
static int iwn_set_critical_temp(struct iwn_softc *sc);
static int iwn_get_noise(const struct iwn_rx_general_stats *stats);
static void iwn_collect_noise(struct iwn_softc *sc, const struct iwn_rx_general_stats *stats);
static int iwn5000_init_gains(struct iwn_softc *sc);
static int iwn5000_set_gains(struct iwn_softc *sc);
static void iwn_tune_sensitivity(struct iwn_softc *sc, const struct iwn_rx_stats *stats);
static int iwn_send_sensitivity(struct iwn_softc *sc);
static int iwn_send_btcoex(struct iwn_softc *sc);
static int iwn_send_advanced_btcoex(struct iwn_softc *sc);
static int iwn5000_runtime_calib(struct iwn_softc *sc);
static int iwn5000_query_calibration(struct iwn_softc *sc);
static int iwn5000_send_calibration(struct iwn_softc *sc);
static int iwn5000_send_wimax_coex(struct iwn_softc *sc);
static int iwn5000_crystal_calib(struct iwn_softc *sc);
static int iwn6000_temp_offset_calib(struct iwn_softc *sc);
static int iwn2000_temp_offset_calib(struct iwn_softc *sc);
static int iwn5000_post_alive(struct iwn_softc *sc);
static int iwn5000_load_firmware(struct iwn_softc *sc);
static int iwn_read_firmware_tlv(struct iwn_softc *sc, struct iwn_fw_info *fw, uint16_t alt);
static int iwn_read_firmware(struct iwn_softc *sc);
static int iwn_clock_wait(struct iwn_softc *sc);
static int iwn_apm_init(struct iwn_softc *sc);
static void iwn_apm_stop_master(struct iwn_softc *sc);
static void iwn_apm_stop(struct iwn_softc *sc);
static int iwn5000_nic_config(struct iwn_softc *sc);
static int iwn_hw_prepare(struct iwn_softc *sc);
static int iwn_hw_init(struct iwn_softc *sc);
static int iwn_config(struct iwn_softc *sc);
static int iwn5000_load_firmware_section(struct iwn_softc *, uint32_t, const uint8_t *, int);
static int dvm_wait(struct iwn_softc *sc, const bool *what, int ms);
static void iwn_reset_tx_ring(struct iwn_softc *sc, struct iwn_tx_ring *ring);

int
iwn_nic_lock(struct iwn_softc *sc)
{
	int ntries;

	/* Request exclusive access to NIC. */
	if (sc->gone)
		return EIO;
	IWN_SETBITS(sc, IWN_GP_CNTRL, IWN_GP_CNTRL_MAC_ACCESS_REQ);

	/* Spin until we actually get the lock. */
	for (ntries = 0; ntries < 1000; ntries++) {
		if ((IWN_READ(sc, IWN_GP_CNTRL) &
		     (IWN_GP_CNTRL_MAC_ACCESS_ENA | IWN_GP_CNTRL_SLEEP)) ==
		    IWN_GP_CNTRL_MAC_ACCESS_ENA)
			return 0;
		DELAY(10);
	}
	return ETIMEDOUT;
}

void
iwn_nic_unlock(struct iwn_softc *sc)
{
	IWN_CLRBITS(sc, IWN_GP_CNTRL, IWN_GP_CNTRL_MAC_ACCESS_REQ);
}

uint32_t
iwn_prph_read(struct iwn_softc *sc, uint32_t addr)
{
	IWN_WRITE(sc, IWN_PRPH_RADDR, IWN_PRPH_DWORD | addr);
	IWN_BARRIER_READ_WRITE(sc);
	return IWN_READ(sc, IWN_PRPH_RDATA);
}

static void
iwn_prph_write(struct iwn_softc *sc, uint32_t addr, uint32_t data)
{
	IWN_WRITE(sc, IWN_PRPH_WADDR, IWN_PRPH_DWORD | addr);
	IWN_BARRIER_WRITE(sc);
	IWN_WRITE(sc, IWN_PRPH_WDATA, data);
}

static void
iwn_prph_change(struct iwn_softc *sc, uint32_t addr, uint32_t clear, uint32_t set)	/* as dvm_change() */
{
	uint32_t last = 0xffffffff, v;

	for (int i = 0; i < 20; i++, last = v)
		if ((v = iwn_prph_read(sc, addr)) != 0xffffffff && v == last) {
			iwn_prph_write(sc, addr, (v & ~clear) | set);
			return;
		}
}

static void
iwn_prph_setbits(struct iwn_softc *sc, uint32_t addr, uint32_t mask)
{
	iwn_prph_change(sc, addr, 0, mask);
}

static void
iwn_prph_clrbits(struct iwn_softc *sc, uint32_t addr, uint32_t mask)
{
	iwn_prph_change(sc, addr, mask, 0);
}

static uint32_t
iwn_mem_read(struct iwn_softc *sc, uint32_t addr)
{
	IWN_WRITE(sc, IWN_MEM_RADDR, addr);
	IWN_BARRIER_READ_WRITE(sc);
	return IWN_READ(sc, IWN_MEM_RDATA);
}

static void
iwn_mem_write(struct iwn_softc *sc, uint32_t addr, uint32_t data)
{
	IWN_WRITE(sc, IWN_MEM_WADDR, addr);
	IWN_BARRIER_WRITE(sc);
	IWN_WRITE(sc, IWN_MEM_WDATA, data);
}

static void
iwn_mem_write_2(struct iwn_softc *sc, uint32_t addr, uint16_t data)
{
	uint32_t tmp;

	tmp = iwn_mem_read(sc, addr & ~3);
	if (addr & 3)
		tmp = (tmp & 0x0000ffff) | data << 16;
	else
		tmp = (tmp & 0xffff0000) | data;
	iwn_mem_write(sc, addr & ~3, tmp);
}

static void
iwn_mem_read_region_4(struct iwn_softc *sc, uint32_t addr, uint32_t *data,
    int count)
{
	for (; count > 0; count--, addr += 4)
		*data++ = iwn_mem_read(sc, addr);
}

static void
iwn_mem_set_region_4(struct iwn_softc *sc, uint32_t addr, uint32_t val,
    int count)
{
	for (; count > 0; count--, addr += 4)
		iwn_mem_write(sc, addr, val);
}

static int
iwn_eeprom_lock(struct iwn_softc *sc)
{
	int i, ntries;

	for (i = 0; i < 100; i++) {
		/* Request exclusive access to EEPROM. */
		IWN_SETBITS(sc, IWN_HW_IF_CONFIG,
		    IWN_HW_IF_CONFIG_EEPROM_LOCKED);

		/* Spin until we actually get the lock. */
		for (ntries = 0; ntries < 100; ntries++) {
			if (IWN_READ(sc, IWN_HW_IF_CONFIG) &
			    IWN_HW_IF_CONFIG_EEPROM_LOCKED)
				return 0;
			DELAY(10);
		}
	}
	return ETIMEDOUT;
}

static void
iwn_eeprom_unlock(struct iwn_softc *sc)
{
	IWN_CLRBITS(sc, IWN_HW_IF_CONFIG, IWN_HW_IF_CONFIG_EEPROM_LOCKED);
}

/*
 * Initialize access by host to One Time Programmable ROM.
 * NB: This kind of ROM can be found on 1000 or 6000 Series only.
 */
static int
iwn_init_otprom(struct iwn_softc *sc)
{
	uint16_t prev, base, next;
	int count, error;

	/* Wait for clock stabilization before accessing prph. */
	if ((error = iwn_clock_wait(sc)) != 0)
		return error;

	if ((error = iwn_nic_lock(sc)) != 0)
		return error;
	iwn_prph_setbits(sc, IWN_APMG_PS, IWN_APMG_PS_RESET_REQ);
	DELAY(5);
	iwn_prph_clrbits(sc, IWN_APMG_PS, IWN_APMG_PS_RESET_REQ);
	iwn_nic_unlock(sc);

	/* Set auto clock gate disable bit for HW with OTP shadow RAM. */
	if (sc->hw_type != IWN_HW_REV_TYPE_1000) {
		IWN_SETBITS(sc, IWN_DBG_LINK_PWR_MGMT,
		    IWN_RESET_LINK_PWR_MGMT_DIS);
	}
	IWN_CLRBITS(sc, IWN_EEPROM_GP, IWN_EEPROM_GP_IF_OWNER);
	/* Clear ECC status. */
	IWN_SETBITS(sc, IWN_OTP_GP,
	    IWN_OTP_GP_ECC_CORR_STTS | IWN_OTP_GP_ECC_UNCORR_STTS);

	/*
	 * Find the block before last block (contains the EEPROM image)
	 * for HW without OTP shadow RAM.
	 */
	if (sc->hw_type == IWN_HW_REV_TYPE_1000) {
		/* Switch to absolute addressing mode. */
		IWN_CLRBITS(sc, IWN_OTP_GP, IWN_OTP_GP_RELATIVE_ACCESS);
		base = 0;
		for (count = 0; count < IWN1000_OTP_NBLOCKS; count++) {
			error = iwn_read_prom_data(sc, base, &next, 2);
			if (error != 0)
				return error;
			if (next == 0)	/* End of linked-list. */
				break;
			prev = base;
			base = letoh16(next);
		}
		if (count == 0 || count == IWN1000_OTP_NBLOCKS)
			return EIO;
		/* Skip "next" word. */
		sc->prom_base = prev + 1;
	}
	return 0;
}

static int
iwn_read_prom_data(struct iwn_softc *sc, uint32_t addr, void *data, int count)
{
	uint8_t *out = data;
	uint32_t val, tmp;
	int ntries;

	memset(data, 0, count);
	addr += sc->prom_base;
	for (; count > 0; count -= 2, addr++) {
		IWN_WRITE(sc, IWN_EEPROM, addr << 2);
		for (ntries = 0; ntries < 10; ntries++) {
			val = IWN_READ(sc, IWN_EEPROM);
			if (val & IWN_EEPROM_READ_VALID)
				break;
			DELAY(5);
		}
		if (ntries == 10) {
			sc->prom_bad++;
			dvm_log(sc, "timeout reading ROM at 0x%x\n", addr);
			return ETIMEDOUT;
		}
		if (sc->sc_flags & IWN_FLAG_HAS_OTPROM) {
			/* OTPROM, check for ECC errors. */
			tmp = IWN_READ(sc, IWN_OTP_GP);
			if (tmp & IWN_OTP_GP_ECC_UNCORR_STTS) {
				sc->prom_bad++;
				dvm_log(sc, "OTPROM ECC error at 0x%x\n", addr);
				return EIO;
			}
			if (tmp & IWN_OTP_GP_ECC_CORR_STTS) {
				/* Correctable ECC error, clear bit. */
				IWN_SETBITS(sc, IWN_OTP_GP,
				    IWN_OTP_GP_ECC_CORR_STTS);
			}
		}
		*out++ = val >> 16;
		if (count > 1)
			*out++ = val >> 24;
	}
	return 0;
}

static void
iwn_reset_rx_ring(struct iwn_softc *sc, struct iwn_rx_ring *ring)
{
	int ntries;

	if (iwn_nic_lock(sc) == 0) {
		IWN_WRITE(sc, IWN_FH_RX_CONFIG, 0);
		for (ntries = 0; ntries < 1000; ntries++) {
			if (IWN_READ(sc, IWN_FH_RX_STATUS) &
			    IWN_FH_RX_STATUS_IDLE)
				break;
			DELAY(10);
		}
		iwn_nic_unlock(sc);
	}
	ring->cur = 0;
	memset(ring->stat, 0, sizeof *ring->stat);	/* the card starts at 0 again */
	sc->last_rx_valid = 0;
}

static void
iwn5000_ict_reset(struct iwn_softc *sc)
{
	/* Disable interrupts. */
	IWN_WRITE(sc, IWN_INT_MASK, 0);

	/* Reset ICT table. */
	memset(sc->ict, 0, IWN_ICT_SIZE);
	sc->ict_cur = 0;

	/* Set physical address of ICT table (4KB aligned). */
	IWN_WRITE(sc, IWN_DRAM_INT_TBL, IWN_DRAM_INT_TBL_ENABLE |
	    IWN_DRAM_INT_TBL_WRAP_CHECK | sc->ict_paddr >> 12);

	/* Enable periodic RX interrupt. */
	sc->int_mask |= IWN_INT_RX_PERIODIC;
	/* Switch to ICT interrupt mode in driver. */
	sc->sc_flags |= IWN_FLAG_USE_ICT;

	/* Re-enable interrupts. */
	IWN_WRITE(sc, IWN_INT, 0xffffffff);
	IWN_WRITE(sc, IWN_INT_MASK, sc->int_mask);
}

static void
iwn5000_read_eeprom(struct iwn_softc *sc)
{
	struct iwn5000_eeprom_calib_hdr hdr;
	int32_t volt;
	uint32_t base, addr;
	uint16_t val;
	int i;

	/* Read regulatory domain (4 ASCII characters). */
	iwn_read_prom_data(sc, IWN5000_EEPROM_REG, &val, 2);
	base = letoh16(val);
	iwn_read_prom_data(sc, base + IWN5000_EEPROM_DOMAIN,
	    sc->eeprom_domain, 4);

	/* Read the list of authorized channels. */
	for (i = 0; i < 7; i++) {
		addr = base + iwn5000_regulatory_bands[i];
		iwn_read_eeprom_channels(sc, i, addr);
	}

	/* Read enhanced TX power information for 6000 Series. */
	if (sc->hw_type >= IWN_HW_REV_TYPE_6000)
		iwn_read_eeprom_enhinfo(sc);

	iwn_read_prom_data(sc, IWN5000_EEPROM_CAL, &val, 2);
	base = letoh16(val);
	iwn_read_prom_data(sc, base, &hdr, sizeof hdr);
	sc->calib_ver = hdr.version;

	if (sc->hw_type == IWN_HW_REV_TYPE_2030 ||
	    sc->hw_type == IWN_HW_REV_TYPE_2000 ||
	    sc->hw_type == IWN_HW_REV_TYPE_135 ||
	    sc->hw_type == IWN_HW_REV_TYPE_105) {
		sc->eeprom_voltage = letoh16(hdr.volt);
		iwn_read_prom_data(sc, base + IWN5000_EEPROM_TEMP, &val, 2);
		sc->eeprom_temp = letoh16(val);
		iwn_read_prom_data(sc, base + IWN2000_EEPROM_RAWTEMP, &val, 2);
		sc->eeprom_rawtemp = letoh16(val);
	}

	if (sc->hw_type == IWN_HW_REV_TYPE_5150) {
		/* Compute temperature offset. */
		iwn_read_prom_data(sc, base + IWN5000_EEPROM_TEMP, &val, 2);
		sc->eeprom_temp = letoh16(val);
		iwn_read_prom_data(sc, base + IWN5000_EEPROM_VOLT, &val, 2);
		volt = letoh16(val);
		sc->temp_off = sc->eeprom_temp - (volt / -5);
	} else {
		/* Read crystal calibration. */
		iwn_read_prom_data(sc, base + IWN5000_EEPROM_CRYSTAL,
		    &sc->eeprom_crystal, sizeof (uint32_t));
	}
}

static void
iwn_read_eeprom_enhinfo(struct iwn_softc *sc)
{
	struct iwn_eeprom_enhinfo enhinfo[35];
	uint16_t val, base;
	int8_t maxpwr;
	int i;

	iwn_read_prom_data(sc, IWN5000_EEPROM_REG, &val, 2);
	base = letoh16(val);
	iwn_read_prom_data(sc, base + IWN6000_EEPROM_ENHINFO,
	    enhinfo, sizeof enhinfo);

	memset(sc->enh_maxpwr, 0, sizeof sc->enh_maxpwr);
	for (i = 0; i < nitems(enhinfo); i++) {
		if ((enhinfo[i].flags & IWN_TXP_VALID) == 0)
			continue;	/* Skip invalid entries. */

		maxpwr = 0;
		if (sc->txchainmask & IWN_ANT_A)
			maxpwr = MAX(maxpwr, enhinfo[i].chain[0]);
		if (sc->txchainmask & IWN_ANT_B)
			maxpwr = MAX(maxpwr, enhinfo[i].chain[1]);
		if (sc->txchainmask & IWN_ANT_C)
			maxpwr = MAX(maxpwr, enhinfo[i].chain[2]);
		if (sc->ntxchains == 2)
			maxpwr = MAX(maxpwr, enhinfo[i].mimo2);
		else if (sc->ntxchains == 3)
			maxpwr = MAX(maxpwr, enhinfo[i].mimo3);
		maxpwr /= 2;	/* Convert half-dBm to dBm. */

		sc->enh_maxpwr[i] = maxpwr;
	}
}

static int
iwn_read_eeprom(struct iwn_softc *sc)
{
	uint16_t val;
	int error;

	/* Check whether adapter has an EEPROM or an OTPROM. */
	if (sc->hw_type >= IWN_HW_REV_TYPE_1000 &&
	    (IWN_READ(sc, IWN_OTP_GP) & IWN_OTP_GP_DEV_SEL_OTP))
		sc->sc_flags |= IWN_FLAG_HAS_OTPROM;

	/* Adapter has to be powered on for EEPROM access to work. */
	if ((error = iwn_apm_init(sc)) != 0) {
		dvm_log(sc, "could not power ON adapter\n");
		return error;
	}

	if ((IWN_READ(sc, IWN_EEPROM_GP) & 0x7) == 0) {
		dvm_log(sc, "bad ROM signature\n");
		return EIO;
	}
	if ((error = iwn_eeprom_lock(sc)) != 0) {
		dvm_log(sc, "could not lock ROM (error=%d)\n", error);
		return error;
	}
	if (sc->sc_flags & IWN_FLAG_HAS_OTPROM) {
		if ((error = iwn_init_otprom(sc)) != 0) {
			dvm_log(sc, "could not initialize OTPROM\n");
			return error;
		}
	}

	iwn_read_prom_data(sc, IWN_EEPROM_SKU_CAP, &val, 2);
	/* Check if HT support is bonded out. */
	if (val & htole16(IWN_EEPROM_SKU_CAP_11N))
		sc->sc_flags |= IWN_FLAG_HAS_11N;

	iwn_read_prom_data(sc, IWN_EEPROM_RFCFG, &val, 2);
	sc->rfcfg = letoh16(val);
	/* Read Tx/Rx chains from ROM unless it's known to be broken. */
	if (sc->txchainmask == 0)
		sc->txchainmask = IWN_RFCFG_TXANTMSK(sc->rfcfg);
	if (sc->rxchainmask == 0)
		sc->rxchainmask = IWN_RFCFG_RXANTMSK(sc->rfcfg);

	/* Read MAC address. */
	iwn_read_prom_data(sc, IWN_EEPROM_MAC, sc->myaddr, 6);

	/* Read adapter-specific information from EEPROM. */
	iwn5000_read_eeprom(sc);

	iwn_apm_stop(sc);	/* Power OFF adapter. */

	iwn_eeprom_unlock(sc);
	return 0;
}

/*
 * Process an INT_WAKEUP interrupt raised when the microcontroller wakes up
 * from power-down sleep mode.
 */
static void
iwn_wakeup_intr(struct iwn_softc *sc)
{
	int qid;


	/* Wakeup RX and TX rings. */
	IWN_WRITE(sc, IWN_FH_RX_WPTR, sc->rxq.cur & ~7);
	for (qid = 0; qid < sc->ntxqs; qid++) {
		struct iwn_tx_ring *ring = &sc->txq[qid];
		IWN_WRITE(sc, IWN_HBUS_TARG_WRPTR, qid << 8 | ring->cur);
	}
}

/*
 * Dump the error log of the firmware when a firmware panic occurs.  Although
 * we can't debug the firmware because it is neither open source nor free, it
 * can help us to identify certain classes of problems.
 */
static void
iwn_fatal_intr(struct iwn_softc *sc)
{
	struct iwn_fw_dump dump;
	int i;

	/* Check that the error log address is valid. */
	if (sc->errptr < IWN_FW_DATA_BASE ||
	    sc->errptr + sizeof (dump) >
	    IWN_FW_DATA_BASE + sc->fw_data_maxsz) {
		dvm_log(sc, "bad firmware error log address 0x%08x\n", sc->errptr);
		return;
	}
	if (iwn_nic_lock(sc) != 0) {
		dvm_log(sc, "could not read firmware error log\n");
		return;
	}
	/* Read firmware error log from SRAM. */
	iwn_mem_read_region_4(sc, sc->errptr, (uint32_t *)&dump,
	    sizeof (dump) / sizeof (uint32_t));
	iwn_nic_unlock(sc);

	if (dump.valid == 0) {
		dvm_log(sc, "firmware error log is empty\n");
		return;
	}
	dvm_log(sc, "firmware error log:\n");
	dvm_log(sc, " error type      = \"%s\" (0x%08X)\n",
	    (dump.id < nitems(iwn_fw_errmsg)) ?
		iwn_fw_errmsg[dump.id] : "UNKNOWN",
	    dump.id);
	dvm_log(sc, " program counter = 0x%08X\n", dump.pc);
	dvm_log(sc, " source line     = 0x%08X\n", dump.src_line);
	dvm_log(sc, " error data      = 0x%08X%08X\n",
	    dump.error_data[0], dump.error_data[1]);
	dvm_log(sc, " branch link     = 0x%08X%08X\n",
	    dump.branch_link[0], dump.branch_link[1]);
	dvm_log(sc, " interrupt link  = 0x%08X%08X\n",
	    dump.interrupt_link[0], dump.interrupt_link[1]);
	dvm_log(sc, " time            = %u\n", dump.time[0]);

	/* Dump driver status (TX and RX rings) while we're here. */
	dvm_log(sc, "driver status:\n");
	for (i = 0; i < sc->ntxqs; i++) {
		struct iwn_tx_ring *ring = &sc->txq[i];
		dvm_log(sc, " tx ring %2d: qid=%-2d cur=%-3d queued=%-3d\n",
		    i, ring->qid, ring->cur, ring->queued);
	}
	dvm_log(sc, " rx ring: cur=%d\n", sc->rxq.cur);
	dvm_log(sc, " rxon: channel %u, associd %u\n", sc->rxon.chan, letoh16(sc->rxon.associd));
}

int
iwn5000_add_node(struct iwn_softc *sc, struct iwn_node_info *node, int async)
{
	/* Direct mapping. */
	return iwn_cmd(sc, IWN_CMD_ADD_NODE, node, sizeof (*node), async);
}

/*
 * Broadcast node is used to send group-addressed and management frames.
 */
static int
iwn_add_broadcast_node(struct iwn_softc *sc, int async, int ridx)
{
	struct iwn_node_info node;
	struct iwn_cmd_link_quality linkq;
	const struct iwn_rate *rinfo;
	uint8_t txant;
	int i, error;

	memset(&node, 0, sizeof node);
	IEEE80211_ADDR_COPY(node.macaddr, etherbroadcastaddr);
	node.id = sc->broadcast_id;
	if ((error = iwn5000_add_node(sc, &node, async)) != 0)
		return error;

	/* Use the first valid TX antenna. */
	txant = IWN_LSB(sc->txchainmask);

	memset(&linkq, 0, sizeof linkq);
	linkq.id = sc->broadcast_id;
	linkq.antmsk_1stream = txant;
	linkq.antmsk_2stream = IWN_ANT_AB;
	linkq.ampdu_max = IWN_AMPDU_MAX_NO_AGG;
	linkq.ampdu_threshold = 3;
	linkq.ampdu_limit = htole16(4000);	/* 4ms */

	/* Use lowest mandatory bit-rate. */
	rinfo = &iwn_rates[ridx];
	linkq.retry[0].plcp = rinfo->plcp;
	linkq.retry[0].rflags = rinfo->flags;
	linkq.retry[0].rflags |= IWN_RFLAG_ANT(txant);
	/* Use same bit-rate for all TX retries. */
	for (i = 1; i < IWN_MAX_TX_RETRIES; i++) {
		linkq.retry[i].plcp = linkq.retry[0].plcp;
		linkq.retry[i].rflags = linkq.retry[0].rflags;
	}
	return iwn_cmd(sc, IWN_CMD_LINK_QUALITY, &linkq, sizeof linkq, async);
}

void
iwn_set_led(struct iwn_softc *sc, uint8_t which, uint8_t off, uint8_t on)
{
	struct iwn_cmd_led led;

	/* Clear microcode LED ownership. */
	IWN_CLRBITS(sc, IWN_LED, IWN_LED_BSM_CTRL);

	led.which = which;
	led.unit = htole32(10000);	/* on/off in unit of 100ms */
	led.off = off;
	led.on = on;
	(void)iwn_cmd(sc, IWN_CMD_SET_LED, &led, sizeof led, 1);
}

/*
 * Set the critical temperature at which the firmware will stop the radio
 * and notify us.
 */
static int
iwn_set_critical_temp(struct iwn_softc *sc)
{
	struct iwn_critical_temp crit;
	int32_t temp;

	IWN_WRITE(sc, IWN_UCODE_GP1_CLR, IWN_UCODE_GP1_CTEMP_STOP_RF);

	if (sc->hw_type == IWN_HW_REV_TYPE_5150)
		temp = (IWN_CTOK(110) - sc->temp_off) * -5;
	else if (sc->hw_type == IWN_HW_REV_TYPE_4965)
		temp = IWN_CTOK(110);
	else
		temp = 110;
	memset(&crit, 0, sizeof crit);
	crit.tempR = htole32(temp);
	return iwn_cmd(sc, IWN_CMD_SET_CRITICAL_TEMP, &crit, sizeof crit, 0);
}

/*
 * Set STA mode power saving level (between 0 and 5).
 * Level 0 is CAM (Continuously Aware Mode), 5 is for maximum power saving.
 */
int
iwn_set_pslevel(struct iwn_softc *sc, int dtim, int level, int async)
{
	struct iwn_pmgt_cmd cmd;
	const struct iwn_pmgt *pmgt;
	uint32_t max, skip_dtim;
	uint32_t reg;
	int i;

	/* Select which PS parameters to use. */
	if (dtim <= 2)
		pmgt = &iwn_pmgt[0][level];
	else if (dtim <= 10)
		pmgt = &iwn_pmgt[1][level];
	else
		pmgt = &iwn_pmgt[2][level];

	memset(&cmd, 0, sizeof cmd);
	if (level != 0)	/* not CAM */
		cmd.flags |= htole16(IWN_PS_ALLOW_SLEEP);
	if (level == 5)
		cmd.flags |= htole16(IWN_PS_FAST_PD);
	/* Retrieve PCIe Active State Power Management (ASPM). */
	reg = pci_conf_read(sc, sc->sc_cap_off + PCI_PCIE_LCSR);
	if (!(reg & PCI_PCIE_LCSR_ASPM_L0S))	/* L0s Entry disabled. */
		cmd.flags |= htole16(IWN_PS_PCI_PMGT);
	cmd.rxtimeout = htole32(pmgt->rxtimeout * 1024);
	cmd.txtimeout = htole32(pmgt->txtimeout * 1024);

	if (dtim == 0) {
		dtim = 1;
		skip_dtim = 0;
	} else
		skip_dtim = pmgt->skip_dtim;
	if (skip_dtim != 0) {
		cmd.flags |= htole16(IWN_PS_SLEEP_OVER_DTIM);
		max = pmgt->intval[4];
		if (max == (uint32_t)-1)
			max = dtim * (skip_dtim + 1);
		else if (max > dtim)
			max = (max / dtim) * dtim;
	} else
		max = dtim;
	for (i = 0; i < 5; i++)
		cmd.intval[i] = htole32(MIN(max, pmgt->intval[i]));

	return iwn_cmd(sc, IWN_CMD_SET_POWER_MODE, &cmd, sizeof cmd, async);
}

int
iwn5000_set_txpower(struct iwn_softc *sc, int async)
{
	struct iwn5000_cmd_txpower cmd;

	/*
	 * TX power calibration is handled automatically by the firmware
	 * for 5000 Series.
	 */
	memset(&cmd, 0, sizeof cmd);
	cmd.global_limit = 2 * IWN5000_TXPOWER_MAX_DBM;	/* 16 dBm */
	cmd.flags = IWN5000_TXPOWER_NO_CLOSED;
	cmd.srv_limit = IWN5000_TXPOWER_AUTO;
	return iwn_cmd(sc, IWN_CMD_TXPOWER_DBM, &cmd, sizeof cmd, async);
}

int
iwn5000_get_rssi(const struct iwn_rx_stat *stat)
{
	struct iwn5000_rx_phystat *phy = (void *)stat->phybuf;
	uint8_t agc;
	int rssi;

	agc = (letoh32(phy->agc) >> 9) & 0x7f;

	rssi = MAX(letoh16(phy->rssi[0]) & 0xff,
		   letoh16(phy->rssi[1]) & 0xff);
	rssi = MAX(letoh16(phy->rssi[2]) & 0xff, rssi);

	return rssi - agc - IWN_RSSI_TO_DBM;
}

/*
 * Retrieve the average noise (in dBm) among receivers.
 */
static int
iwn_get_noise(const struct iwn_rx_general_stats *stats)
{
	int i, total, nbant, noise;

	total = nbant = 0;
	for (i = 0; i < 3; i++) {
		if ((noise = letoh32(stats->noise[i]) & 0xff) == 0)
			continue;
		total += noise;
		nbant++;
	}
	/* There should be at least one antenna but check anyway. */
	return (nbant == 0) ? -127 : (total / nbant) - 107;
}

/*
 * Initialize sensitivity calibration state machine.
 */
int
iwn_init_sensitivity(struct iwn_softc *sc)
{
	struct iwn_calib_state *calib = &sc->calib;
	uint32_t flags;
	int error;

	/* Reset calibration state machine. */
	memset(calib, 0, sizeof (*calib));
	calib->state = IWN_CALIB_STATE_INIT;
	calib->cck_state = IWN_CCK_STATE_HIFA;
	/* Set initial correlation values. */
	calib->ofdm_x1     = sc->limits->min_ofdm_x1;
	calib->ofdm_mrc_x1 = sc->limits->min_ofdm_mrc_x1;
	calib->ofdm_x4     = sc->limits->min_ofdm_x4;
	calib->ofdm_mrc_x4 = sc->limits->min_ofdm_mrc_x4;
	calib->cck_x4      = 125;
	calib->cck_mrc_x4  = sc->limits->min_cck_mrc_x4;
	calib->energy_cck  = sc->limits->energy_cck;

	/* Write initial sensitivity. */
	if ((error = iwn_send_sensitivity(sc)) != 0)
		return error;

	/* Write initial gains. */
	if ((error = iwn5000_init_gains(sc)) != 0)
		return error;

	/* Request statistics at each beacon interval. */
	flags = 0;
	return iwn_cmd(sc, IWN_CMD_GET_STATISTICS, &flags, sizeof flags, 1);
}

/*
 * Collect noise and RSSI statistics for the first 20 beacons received
 * after association and use them to determine connected antennas and
 * to set differential gains.
 */
static void
iwn_collect_noise(struct iwn_softc *sc,
    const struct iwn_rx_general_stats *stats)
{
	struct iwn_calib_state *calib = &sc->calib;
	uint32_t val;
	int i;

	/* Accumulate RSSI and noise for all 3 antennas. */
	for (i = 0; i < 3; i++) {
		calib->rssi[i] += letoh32(stats->rssi[i]) & 0xff;
		calib->noise[i] += letoh32(stats->noise[i]) & 0xff;
	}
	/* NB: We update differential gains only once after 20 beacons. */
	if (++calib->nbeacons < 20)
		return;

	/* Determine highest average RSSI. */
	val = MAX(calib->rssi[0], calib->rssi[1]);
	val = MAX(calib->rssi[2], val);

	/* Determine which antennas are connected. */
	sc->chainmask = sc->rxchainmask;
	for (i = 0; i < 3; i++)
		if (val - calib->rssi[i] > 15 * 20)
			sc->chainmask &= ~(1 << i);

	/* If none of the TX antennas are connected, keep at least one. */
	if ((sc->chainmask & sc->txchainmask) == 0)
		sc->chainmask |= IWN_LSB(sc->txchainmask);

	(void)iwn5000_set_gains(sc);
	calib->state = IWN_CALIB_STATE_RUN;

#ifdef notyet
	/* XXX Disable RX chains with no antennas connected. */
	sc->rxon.rxchain = htole16(IWN_RXCHAIN_SEL(sc->chainmask));
	(void)iwn_cmd(sc, IWN_CMD_RXON, &sc->rxon, sc->rxonsz, 1);
#endif

	/* Enable power-saving mode if requested by user. */
	if (0)	/* (no power saving on this side) */
		(void)iwn_set_pslevel(sc, 0, 3, 1);
}

static int
iwn5000_init_gains(struct iwn_softc *sc)
{
	struct iwn_phy_calib cmd;

	memset(&cmd, 0, sizeof cmd);
	cmd.code = sc->reset_noise_gain;
	cmd.ngroups = 1;
	cmd.isvalid = 1;
	return iwn_cmd(sc, IWN_CMD_PHY_CALIB, &cmd, sizeof cmd, 1);
}

static int
iwn5000_set_gains(struct iwn_softc *sc)
{
	struct iwn_calib_state *calib = &sc->calib;
	struct iwn_phy_calib_gain cmd;
	int i, ant, div, delta;

	/* We collected 20 beacons and !=6050 need a 1.5 factor. */
	div = (sc->hw_type == IWN_HW_REV_TYPE_6050) ? 20 : 30;

	memset(&cmd, 0, sizeof cmd);
	cmd.code = sc->noise_gain;
	cmd.ngroups = 1;
	cmd.isvalid = 1;
	/*
	 * Get first available RX antenna as referential.
	 * IWN_LSB() return values start with 1, but antenna gain array
	 * cmd.gain[] and noise array calib->noise[] start with 0.
	 */
	ant = IWN_LSB(sc->rxchainmask) - 1;

	/* Set differential gains for other antennas. */
	for (i = ant + 1; i < 3; i++) {
		if (sc->chainmask & (1 << i)) {
			/* The delta is relative to antenna "ant". */
			delta = ((int32_t)calib->noise[ant] -
			    (int32_t)calib->noise[i]) / div;
			/* Limit to [-4.5dB,+4.5dB]. */
			cmd.gain[i] = MIN(abs(delta), 3);
			if (delta < 0)
				cmd.gain[i] |= 1 << 2;	/* sign bit */
		}
	}
	return iwn_cmd(sc, IWN_CMD_PHY_CALIB, &cmd, sizeof cmd, 1);
}

/*
 * Tune RF RX sensitivity based on the number of false alarms detected
 * during the last beacon period.
 */
static void
iwn_tune_sensitivity(struct iwn_softc *sc, const struct iwn_rx_stats *stats)
{
#define inc(val, inc, max)			\
	if ((val) < (max)) {			\
		if ((val) < (max) - (inc))	\
			(val) += (inc);		\
		else				\
			(val) = (max);		\
		needs_update = 1;		\
	}
#define dec(val, dec, min)			\
	if ((val) > (min)) {			\
		if ((val) > (min) + (dec))	\
			(val) -= (dec);		\
		else				\
			(val) = (min);		\
		needs_update = 1;		\
	}

	const struct iwn_sensitivity_limits *limits = sc->limits;
	struct iwn_calib_state *calib = &sc->calib;
	uint32_t val, rxena, fa;
	uint32_t energy[3], energy_min;
	uint8_t noise[3], noise_ref;
	int i, needs_update = 0;

	/* Check that we've been enabled long enough. */
	if ((rxena = letoh32(stats->general.load)) == 0)
		return;

	/* Compute number of false alarms since last call for OFDM. */
	fa  = letoh32(stats->ofdm.bad_plcp) - calib->bad_plcp_ofdm;
	fa += letoh32(stats->ofdm.fa) - calib->fa_ofdm;
	fa *= 200 * IEEE80211_DUR_TU;	/* 200TU */

	/* Save counters values for next call. */
	calib->bad_plcp_ofdm = letoh32(stats->ofdm.bad_plcp);
	calib->fa_ofdm = letoh32(stats->ofdm.fa);

	if (fa > 50 * rxena) {
		/* High false alarm count, decrease sensitivity. */
		inc(calib->ofdm_x1,     1, limits->max_ofdm_x1);
		inc(calib->ofdm_mrc_x1, 1, limits->max_ofdm_mrc_x1);
		inc(calib->ofdm_x4,     1, limits->max_ofdm_x4);
		inc(calib->ofdm_mrc_x4, 1, limits->max_ofdm_mrc_x4);

	} else if (fa < 5 * rxena) {
		/* Low false alarm count, increase sensitivity. */
		dec(calib->ofdm_x1,     1, limits->min_ofdm_x1);
		dec(calib->ofdm_mrc_x1, 1, limits->min_ofdm_mrc_x1);
		dec(calib->ofdm_x4,     1, limits->min_ofdm_x4);
		dec(calib->ofdm_mrc_x4, 1, limits->min_ofdm_mrc_x4);
	}

	/* Compute maximum noise among 3 receivers. */
	for (i = 0; i < 3; i++)
		noise[i] = (letoh32(stats->general.noise[i]) >> 8) & 0xff;
	val = MAX(noise[0], noise[1]);
	val = MAX(noise[2], val);
	/* Insert it into our samples table. */
	calib->noise_samples[calib->cur_noise_sample] = val;
	calib->cur_noise_sample = (calib->cur_noise_sample + 1) % 20;

	/* Compute maximum noise among last 20 samples. */
	noise_ref = calib->noise_samples[0];
	for (i = 1; i < 20; i++)
		noise_ref = MAX(noise_ref, calib->noise_samples[i]);

	/* Compute maximum energy among 3 receivers. */
	for (i = 0; i < 3; i++)
		energy[i] = letoh32(stats->general.energy[i]);
	val = MIN(energy[0], energy[1]);
	val = MIN(energy[2], val);
	/* Insert it into our samples table. */
	calib->energy_samples[calib->cur_energy_sample] = val;
	calib->cur_energy_sample = (calib->cur_energy_sample + 1) % 10;

	/* Compute minimum energy among last 10 samples. */
	energy_min = calib->energy_samples[0];
	for (i = 1; i < 10; i++)
		energy_min = MAX(energy_min, calib->energy_samples[i]);
	energy_min += 6;

	/* Compute number of false alarms since last call for CCK. */
	fa  = letoh32(stats->cck.bad_plcp) - calib->bad_plcp_cck;
	fa += letoh32(stats->cck.fa) - calib->fa_cck;
	fa *= 200 * IEEE80211_DUR_TU;	/* 200TU */

	/* Save counters values for next call. */
	calib->bad_plcp_cck = letoh32(stats->cck.bad_plcp);
	calib->fa_cck = letoh32(stats->cck.fa);

	if (fa > 50 * rxena) {
		/* High false alarm count, decrease sensitivity. */
		calib->cck_state = IWN_CCK_STATE_HIFA;
		calib->low_fa = 0;

		if (calib->cck_x4 > 160) {
			calib->noise_ref = noise_ref;
			if (calib->energy_cck > 2)
				dec(calib->energy_cck, 2, energy_min);
		}
		if (calib->cck_x4 < 160) {
			calib->cck_x4 = 161;
			needs_update = 1;
		} else
			inc(calib->cck_x4, 3, limits->max_cck_x4);

		inc(calib->cck_mrc_x4, 3, limits->max_cck_mrc_x4);

	} else if (fa < 5 * rxena) {
		/* Low false alarm count, increase sensitivity. */
		calib->cck_state = IWN_CCK_STATE_LOFA;
		calib->low_fa++;

		if (calib->cck_state != IWN_CCK_STATE_INIT &&
		    (((int32_t)calib->noise_ref - (int32_t)noise_ref) > 2 ||
		     calib->low_fa > 100)) {
			inc(calib->energy_cck, 2, limits->min_energy_cck);
			dec(calib->cck_x4,     3, limits->min_cck_x4);
			dec(calib->cck_mrc_x4, 3, limits->min_cck_mrc_x4);
		}
	} else {
		/* Not worth to increase or decrease sensitivity. */
		calib->low_fa = 0;
		calib->noise_ref = noise_ref;

		if (calib->cck_state == IWN_CCK_STATE_HIFA) {
			/* Previous interval had many false alarms. */
			dec(calib->energy_cck, 8, energy_min);
		}
		calib->cck_state = IWN_CCK_STATE_INIT;
	}

	if (needs_update)
		(void)iwn_send_sensitivity(sc);
#undef dec
#undef inc
}

static int
iwn_send_sensitivity(struct iwn_softc *sc)
{
	struct iwn_calib_state *calib = &sc->calib;
	struct iwn_enhanced_sensitivity_cmd cmd;
	int len;

	memset(&cmd, 0, sizeof cmd);
	len = sizeof (struct iwn_sensitivity_cmd);
	cmd.which = IWN_SENSITIVITY_WORKTBL;
	/* OFDM modulation. */
	cmd.corr_ofdm_x1       = htole16(calib->ofdm_x1);
	cmd.corr_ofdm_mrc_x1   = htole16(calib->ofdm_mrc_x1);
	cmd.corr_ofdm_x4       = htole16(calib->ofdm_x4);
	cmd.corr_ofdm_mrc_x4   = htole16(calib->ofdm_mrc_x4);
	cmd.energy_ofdm        = htole16(sc->limits->energy_ofdm);
	cmd.energy_ofdm_th     = htole16(62);
	/* CCK modulation. */
	cmd.corr_cck_x4        = htole16(calib->cck_x4);
	cmd.corr_cck_mrc_x4    = htole16(calib->cck_mrc_x4);
	cmd.energy_cck         = htole16(calib->energy_cck);
	/* Barker modulation: use default values. */
	cmd.corr_barker        = htole16(190);
	cmd.corr_barker_mrc    = htole16(390);
	if (!(sc->sc_flags & IWN_FLAG_ENH_SENS))
		goto send;
	/* Enhanced sensitivity settings. */
	len = sizeof (struct iwn_enhanced_sensitivity_cmd);
	cmd.ofdm_det_slope_mrc = htole16(668);
	cmd.ofdm_det_icept_mrc = htole16(4);
	cmd.ofdm_det_slope     = htole16(486);
	cmd.ofdm_det_icept     = htole16(37);
	cmd.cck_det_slope_mrc  = htole16(853);
	cmd.cck_det_icept_mrc  = htole16(4);
	cmd.cck_det_slope      = htole16(476);
	cmd.cck_det_icept      = htole16(99);
send:
	return iwn_cmd(sc, IWN_CMD_SET_SENSITIVITY, &cmd, len, 1);
}

static int
iwn_send_btcoex(struct iwn_softc *sc)
{
	struct iwn_bluetooth cmd;

	memset(&cmd, 0, sizeof cmd);
	cmd.flags = IWN_BT_COEX_CHAN_ANN | IWN_BT_COEX_BT_PRIO;
	cmd.lead_time = IWN_BT_LEAD_TIME_DEF;
	cmd.max_kill = IWN_BT_MAX_KILL_DEF;
	return iwn_cmd(sc, IWN_CMD_BT_COEX, &cmd, sizeof(cmd), 0);
}

static int
iwn_send_advanced_btcoex(struct iwn_softc *sc)
{
	static const uint32_t btcoex_3wire[12] = {
		0xaaaaaaaa, 0xaaaaaaaa, 0xaeaaaaaa, 0xaaaaaaaa,
		0xcc00ff28, 0x0000aaaa, 0xcc00aaaa, 0x0000aaaa,
		0xc0004000, 0x00004000, 0xf0005000, 0xf0005000,
	};
	struct iwn_btcoex_priotable btprio;
	struct iwn_btcoex_prot btprot;
	int error, i;

	if (sc->hw_type == IWN_HW_REV_TYPE_2030 ||
	    sc->hw_type == IWN_HW_REV_TYPE_135) {
		struct iwn2000_btcoex_config btconfig;

		memset(&btconfig, 0, sizeof btconfig);
		btconfig.flags = IWN_BT_COEX6000_CHAN_INHIBITION |
		    (IWN_BT_COEX6000_MODE_3W << IWN_BT_COEX6000_MODE_SHIFT) |
		    IWN_BT_SYNC_2_BT_DISABLE;
		btconfig.max_kill = 5;
		btconfig.bt3_t7_timer = 1;
		btconfig.kill_ack = htole32(0xffff0000);
		btconfig.kill_cts = htole32(0xffff0000);
		btconfig.sample_time = 2;
		btconfig.bt3_t2_timer = 0xc;
		for (i = 0; i < 12; i++)
			btconfig.lookup_table[i] = htole32(btcoex_3wire[i]);
		btconfig.valid = htole16(0xff);
		btconfig.prio_boost = htole32(0xf0);
		error = iwn_cmd(sc, IWN_CMD_BT_COEX, &btconfig,
		    sizeof(btconfig), 1);
		if (error != 0)
			return (error);
	} else {
		struct iwn6000_btcoex_config btconfig;

		memset(&btconfig, 0, sizeof btconfig);
		btconfig.flags = IWN_BT_COEX6000_CHAN_INHIBITION |
		    (IWN_BT_COEX6000_MODE_3W << IWN_BT_COEX6000_MODE_SHIFT) |
		    IWN_BT_SYNC_2_BT_DISABLE;
		btconfig.max_kill = 5;
		btconfig.bt3_t7_timer = 1;
		btconfig.kill_ack = htole32(0xffff0000);
		btconfig.kill_cts = htole32(0xffff0000);
		btconfig.sample_time = 2;
		btconfig.bt3_t2_timer = 0xc;
		for (i = 0; i < 12; i++)
			btconfig.lookup_table[i] = htole32(btcoex_3wire[i]);
		btconfig.valid = htole16(0xff);
		btconfig.prio_boost = 0xf0;
		error = iwn_cmd(sc, IWN_CMD_BT_COEX, &btconfig,
		    sizeof(btconfig), 1);
		if (error != 0)
			return (error);
	}

	memset(&btprio, 0, sizeof btprio);
	btprio.calib_init1 = 0x6;
	btprio.calib_init2 = 0x7;
	btprio.calib_periodic_low1 = 0x2;
	btprio.calib_periodic_low2 = 0x3;
	btprio.calib_periodic_high1 = 0x4;
	btprio.calib_periodic_high2 = 0x5;
	btprio.dtim = 0x6;
	btprio.scan52 = 0x8;
	btprio.scan24 = 0xa;
	error = iwn_cmd(sc, IWN_CMD_BT_COEX_PRIOTABLE, &btprio, sizeof(btprio),
	    1);
	if (error != 0)
		return (error);

	/* Force BT state machine change */
	memset(&btprot, 0, sizeof btprot);
	btprot.open = 1;
	btprot.type = 1;
	error = iwn_cmd(sc, IWN_CMD_BT_COEX_PROT, &btprot, sizeof(btprot), 1);
	if (error != 0)
		return (error);

	btprot.open = 0;
	return (iwn_cmd(sc, IWN_CMD_BT_COEX_PROT, &btprot, sizeof(btprot), 1));
}

static int
iwn5000_runtime_calib(struct iwn_softc *sc)
{
	struct iwn5000_calib_config cmd;

	memset(&cmd, 0, sizeof cmd);
	cmd.ucode.once.enable = 0xffffffff;
	cmd.ucode.once.start = IWN5000_CALIB_DC;
	return iwn_cmd(sc, IWN5000_CMD_CALIB_CONFIG, &cmd, sizeof(cmd), 0);
}

void
iwn5000_ampdu_tx_start(struct iwn_softc *sc, uint8_t tid, uint16_t ssn)
{
	int qid = IWN5000_FIRST_AGG_TXQUEUE + tid;
	int idx = IWN_AGG_SSN_TO_TXQ_IDX(ssn);

	/* Stop TX scheduler while we're changing its configuration. */
	iwn_prph_write(sc, IWN5000_SCHED_QUEUE_STATUS(qid),
	    IWN5000_TXQ_STATUS_CHGACT);

	/* Assign RA/TID translation to the queue. */
	iwn_mem_write_2(sc, sc->sched_base + IWN5000_SCHED_TRANS_TBL(qid),
	    IWN_ID_BSS << 4 | tid);

	/* Enable chain-building mode for the queue. */
	iwn_prph_setbits(sc, IWN5000_SCHED_QCHAIN_SEL, 1 << qid);

	/* Enable aggregation for the queue. */
	iwn_prph_setbits(sc, IWN5000_SCHED_AGGR_SEL, 1 << qid);

	/* Set starting sequence number from the ADDBA request. */
	sc->txq[qid].cur = sc->txq[qid].read = idx;
	IWN_WRITE(sc, IWN_HBUS_TARG_WRPTR, qid << 8 | idx);
	iwn_prph_write(sc, IWN5000_SCHED_QUEUE_RDPTR(qid), ssn);

	/* Set scheduler window size and frame limit. */
	iwn_mem_write(sc, sc->sched_base + IWN5000_SCHED_QUEUE_OFFSET(qid) + 4,
	    IWN_SCHED_LIMIT << 16 | IWN_SCHED_WINSZ);

	/* Enable interrupts for the queue. */
	iwn_prph_setbits(sc, IWN5000_SCHED_INTR_MASK, 1 << qid);

	/* Mark the queue as active. */
	iwn_prph_write(sc, IWN5000_SCHED_QUEUE_STATUS(qid),
	    IWN5000_TXQ_STATUS_ACTIVE | iwn_tid2fifo[tid]);
}

void
iwn5000_ampdu_tx_stop(struct iwn_softc *sc, uint8_t tid, uint16_t ssn)
{
	int qid = IWN5000_FIRST_AGG_TXQUEUE + tid;
	int idx = IWN_AGG_SSN_TO_TXQ_IDX(ssn);

	/* Stop TX scheduler while we're changing its configuration. */
	iwn_prph_write(sc, IWN5000_SCHED_QUEUE_STATUS(qid),
	    IWN5000_TXQ_STATUS_CHGACT);

	/* Disable aggregation for the queue. */
	iwn_prph_clrbits(sc, IWN5000_SCHED_AGGR_SEL, 1 << qid);

	/* Set starting sequence number from the ADDBA request. */
	sc->txq[qid].cur = sc->txq[qid].read = idx;
	IWN_WRITE(sc, IWN_HBUS_TARG_WRPTR, qid << 8 | idx);
	iwn_prph_write(sc, IWN5000_SCHED_QUEUE_RDPTR(qid), ssn);

	/* Disable interrupts for the queue. */
	iwn_prph_clrbits(sc, IWN5000_SCHED_INTR_MASK, 1 << qid);

	/* Mark the queue as inactive. */
	iwn_prph_write(sc, IWN5000_SCHED_QUEUE_STATUS(qid),
	    IWN5000_TXQ_STATUS_INACTIVE | iwn_tid2fifo[tid]);
}

/*
 * Query calibration tables from the initialization firmware.  We do this
 * only once at first boot.  Called from a process context.
 */
static int
iwn5000_query_calibration(struct iwn_softc *sc)
{
	struct iwn5000_calib_config cmd;
	int error;

	memset(&cmd, 0, sizeof cmd);
	cmd.ucode.once.enable = 0xffffffff;
	cmd.ucode.once.start  = 0xffffffff;
	cmd.ucode.once.send   = 0xffffffff;
	cmd.ucode.flags       = 0xffffffff;
	error = iwn_cmd(sc, IWN5000_CMD_CALIB_CONFIG, &cmd, sizeof cmd, 0);
	if (error != 0)
		return error;

	/* Wait at most two seconds for calibration to complete. */
	if (!(sc->sc_flags & IWN_FLAG_CALIB_DONE))
		error = dvm_wait(sc, &sc->calib_done, 2000);
	return error;
}

/*
 * Send calibration results to the runtime firmware.  These results were
 * obtained on first boot from the initialization firmware.
 */
static int
iwn5000_send_calibration(struct iwn_softc *sc)
{
	int idx, error;

	for (idx = 0; idx < 5; idx++) {
		if (sc->calibcmd[idx].buf == NULL)
			continue;	/* No results available. */
		error = iwn_cmd(sc, IWN_CMD_PHY_CALIB, sc->calibcmd[idx].buf,
		    sc->calibcmd[idx].len, 0);
		if (error != 0) {
			dvm_log(sc, "could not send calibration result\n");
			return error;
		}
	}
	return 0;
}

static int
iwn5000_send_wimax_coex(struct iwn_softc *sc)
{
	struct iwn5000_wimax_coex wimax;

#ifdef notyet
	if (sc->hw_type == IWN_HW_REV_TYPE_6050) {
		/* Enable WiMAX coexistence for combo adapters. */
		wimax.flags =
		    IWN_WIMAX_COEX_ASSOC_WA_UNMASK |
		    IWN_WIMAX_COEX_UNASSOC_WA_UNMASK |
		    IWN_WIMAX_COEX_STA_TABLE_VALID |
		    IWN_WIMAX_COEX_ENABLE;
		memcpy(wimax.events, iwn6050_wimax_events,
		    sizeof iwn6050_wimax_events);
	} else
#endif
	{
		/* Disable WiMAX coexistence. */
		wimax.flags = 0;
		memset(wimax.events, 0, sizeof wimax.events);
	}
	return iwn_cmd(sc, IWN5000_CMD_WIMAX_COEX, &wimax, sizeof wimax, 0);
}

static int
iwn5000_crystal_calib(struct iwn_softc *sc)
{
	struct iwn5000_phy_calib_crystal cmd;

	memset(&cmd, 0, sizeof cmd);
	cmd.code = IWN5000_PHY_CALIB_CRYSTAL;
	cmd.ngroups = 1;
	cmd.isvalid = 1;
	cmd.cap_pin[0] = letoh32(sc->eeprom_crystal) & 0xff;
	cmd.cap_pin[1] = (letoh32(sc->eeprom_crystal) >> 16) & 0xff;
	return iwn_cmd(sc, IWN_CMD_PHY_CALIB, &cmd, sizeof cmd, 0);
}

static int
iwn6000_temp_offset_calib(struct iwn_softc *sc)
{
	struct iwn6000_phy_calib_temp_offset cmd;

	memset(&cmd, 0, sizeof cmd);
	cmd.code = IWN6000_PHY_CALIB_TEMP_OFFSET;
	cmd.ngroups = 1;
	cmd.isvalid = 1;
	if (sc->eeprom_temp != 0)
		cmd.offset = htole16(sc->eeprom_temp);
	else
		cmd.offset = htole16(IWN_DEFAULT_TEMP_OFFSET);
	return iwn_cmd(sc, IWN_CMD_PHY_CALIB, &cmd, sizeof cmd, 0);
}

static int
iwn2000_temp_offset_calib(struct iwn_softc *sc)
{
	struct iwn2000_phy_calib_temp_offset cmd;

	memset(&cmd, 0, sizeof cmd);
	cmd.code = IWN2000_PHY_CALIB_TEMP_OFFSET;
	cmd.ngroups = 1;
	cmd.isvalid = 1;
	if (sc->eeprom_rawtemp != 0) {
		cmd.offset_low = htole16(sc->eeprom_rawtemp);
		cmd.offset_high = htole16(sc->eeprom_temp);
	} else {
		cmd.offset_low = htole16(IWN_DEFAULT_TEMP_OFFSET);
		cmd.offset_high = htole16(IWN_DEFAULT_TEMP_OFFSET);
	}
	cmd.burnt_voltage_ref = htole16(sc->eeprom_voltage);
	return iwn_cmd(sc, IWN_CMD_PHY_CALIB, &cmd, sizeof cmd, 0);
}

/*
 * This function is called after the initialization or runtime firmware
 * notifies us of its readiness (called in a process context).
 */
static int
iwn5000_post_alive(struct iwn_softc *sc)
{
	int error, qid;

	/* Switch to using ICT interrupt mode. */
	iwn5000_ict_reset(sc);

	if ((error = iwn_nic_lock(sc)) != 0)
		return error;

	/* Clear TX scheduler state in SRAM. */
	sc->sched_base = iwn_prph_read(sc, IWN_SCHED_SRAM_ADDR);
	iwn_mem_set_region_4(sc, sc->sched_base + IWN5000_SCHED_CTX_OFF, 0,
	    IWN5000_SCHED_CTX_LEN / sizeof (uint32_t));

	/* Set physical address of TX scheduler rings (1KB aligned). */
	iwn_prph_write(sc, IWN5000_SCHED_DRAM_ADDR, sc->sched_dma.paddr >> 10);

	/* Disable scheduler chain extension (enabled by default in HW). */
	iwn_prph_write(sc, IWN5000_SCHED_CHAINEXT_EN, 0);

	IWN_SETBITS(sc, IWN_FH_TX_CHICKEN, IWN_FH_TX_CHICKEN_SCHED_RETRY);

	/* Enable chain mode for all queues, except command queue. */
	iwn_prph_write(sc, IWN5000_SCHED_QCHAIN_SEL, 0xfffef);
	iwn_prph_write(sc, IWN5000_SCHED_AGGR_SEL, 0);

	for (qid = 0; qid < IWN5000_NTXQUEUES; qid++) {
		iwn_prph_write(sc, IWN5000_SCHED_QUEUE_RDPTR(qid), 0);
		IWN_WRITE(sc, IWN_HBUS_TARG_WRPTR, qid << 8 | 0);

		iwn_mem_write(sc, sc->sched_base +
		    IWN5000_SCHED_QUEUE_OFFSET(qid), 0);
		/* Set scheduler window size and frame limit. */
		iwn_mem_write(sc, sc->sched_base +
		    IWN5000_SCHED_QUEUE_OFFSET(qid) + 4,
		    IWN_SCHED_LIMIT << 16 | IWN_SCHED_WINSZ);
	}

	/* Enable interrupts for all our 20 queues. */
	iwn_prph_write(sc, IWN5000_SCHED_INTR_MASK, 0xfffff);
	/* Identify TX FIFO rings (0-7). */
	iwn_prph_write(sc, IWN5000_SCHED_TXFACT, 0xff);

	/* Mark TX rings (4 EDCA + cmd + 2 HCCA) as active. */
	for (qid = 0; qid < 7; qid++) {
		static uint8_t qid2fifo[] = { 3, 2, 1, 0, 7, 5, 6 };
		iwn_prph_write(sc, IWN5000_SCHED_QUEUE_STATUS(qid),
		    IWN5000_TXQ_STATUS_ACTIVE | qid2fifo[qid]);
	}
	iwn_nic_unlock(sc);

	/* Configure WiMAX coexistence for combo adapters. */
	error = iwn5000_send_wimax_coex(sc);
	if (error != 0) {
		dvm_log(sc, "could not configure WiMAX coexistence\n");
		return error;
	}
	if (sc->hw_type != IWN_HW_REV_TYPE_5150) {
		/* Perform crystal calibration. */
		error = iwn5000_crystal_calib(sc);
		if (error != 0) {
			dvm_log(sc, "crystal calibration failed\n");
			return error;
		}
	}
	if (!(sc->sc_flags & IWN_FLAG_CALIB_DONE)) {
		/* Query calibration from the initialization firmware. */
		if ((error = iwn5000_query_calibration(sc)) != 0) {
			dvm_log(sc, "could not query calibration\n");
			return error;
		}
		/*
		 * We have the calibration results now, reboot with the
		 * runtime firmware (call ourselves recursively!)
		 */
		iwn_hw_stop(sc);
		error = iwn_hw_init(sc);
	} else {
		/* Send calibration results to runtime firmware. */
		error = iwn5000_send_calibration(sc);
	}
	return error;
}

static int
iwn5000_load_firmware(struct iwn_softc *sc)
{
	struct iwn_fw_part *fw;
	int error;

	/* Load the initialization firmware on first boot only. */
	fw = (sc->sc_flags & IWN_FLAG_CALIB_DONE) ?
	    &sc->fw.main : &sc->fw.init;

	error = iwn5000_load_firmware_section(sc, IWN_FW_TEXT_BASE,
	    fw->text, fw->textsz);
	if (error != 0) {
		dvm_log(sc, "could not load firmware %s section\n", ".text");
		return error;
	}
	error = iwn5000_load_firmware_section(sc, IWN_FW_DATA_BASE,
	    fw->data, fw->datasz);
	if (error != 0) {
		dvm_log(sc, "could not load firmware %s section\n", ".data");
		return error;
	}

	/* Now press "execute". */
	sc->alive = sc->calib_done = false;
	IWN_WRITE(sc, IWN_RESET, 0);
	return 0;
}

/*
 * Extract text and data sections from a TLV firmware image.
 */
static int
iwn_read_firmware_tlv(struct iwn_softc *sc, struct iwn_fw_info *fw,
    uint16_t alt)
{
	const struct iwn_fw_tlv_hdr *hdr;
	const struct iwn_fw_tlv *tlv;
	const uint8_t *ptr, *end;
	uint64_t altmask;
	uint32_t len;

	if (fw->size < sizeof (*hdr)) {
		dvm_log(sc, "firmware too short: %zu bytes\n", fw->size);
		return EINVAL;
	}
	hdr = (const struct iwn_fw_tlv_hdr *)fw->data;
	if (hdr->signature != htole32(IWN_FW_SIGNATURE)) {
		dvm_log(sc, "bad firmware signature 0x%08x\n", letoh32(hdr->signature));
		return EINVAL;
	}

	/*
	 * Select the closest supported alternative that is less than
	 * or equal to the specified one.
	 */
	altmask = letoh64(hdr->altmask);
	while (alt > 0 && !(altmask & (1ULL << alt)))
		alt--;	/* Downgrade. */

	ptr = (const uint8_t *)(hdr + 1);
	end = (const uint8_t *)(fw->data + fw->size);

	/* Parse type-length-value fields. */
	while (ptr + sizeof (*tlv) <= end) {
		tlv = (const struct iwn_fw_tlv *)ptr;
		len = letoh32(tlv->len);

		ptr += sizeof (*tlv);
		if (ptr + len > end) {
			dvm_log(sc, "firmware too short: %zu bytes\n", fw->size);
			return EINVAL;
		}
		/* Skip other alternatives. */
		if (tlv->alt != 0 && tlv->alt != htole16(alt))
			goto next;

		switch (letoh16(tlv->type)) {
		case IWN_FW_TLV_MAIN_TEXT:
			fw->main.text = ptr;
			fw->main.textsz = len;
			break;
		case IWN_FW_TLV_MAIN_DATA:
			fw->main.data = ptr;
			fw->main.datasz = len;
			break;
		case IWN_FW_TLV_INIT_TEXT:
			fw->init.text = ptr;
			fw->init.textsz = len;
			break;
		case IWN_FW_TLV_INIT_DATA:
			fw->init.data = ptr;
			fw->init.datasz = len;
			break;
		case IWN_FW_TLV_BOOT_TEXT:
			fw->boot.text = ptr;
			fw->boot.textsz = len;
			break;
		case IWN_FW_TLV_ENH_SENS:
			if (len !=  0) {
				dvm_log(sc, "TLV type %d has invalid size %u\n", letoh16(tlv->type),
				    len);
				goto next;
			}
			sc->sc_flags |= IWN_FLAG_ENH_SENS;
			break;
		case IWN_FW_TLV_PHY_CALIB:
			if (len != sizeof(uint32_t)) {
				dvm_log(sc, "TLV type %d has invalid size %u\n", letoh16(tlv->type),
				    len);
				goto next;
			}
			if (letoh32(*(const uint32_t *)ptr) <= IWN5000_PHY_CALIB_MAX) {
				sc->reset_noise_gain = letoh32(*(const uint32_t *)ptr);
				sc->noise_gain = letoh32(*(const uint32_t *)ptr) + 1;
			}
			break;
		case IWN_FW_TLV_FLAGS:
			if (len < sizeof(uint32_t))
				break;
			if (len % sizeof(uint32_t))
				break;
			sc->tlv_feature_flags = letoh32(*(const uint32_t *)ptr);
			break;
		default:
			break;
		}
 next:		/* TLV fields are 32-bit aligned. */
		ptr += (len + 3) & ~3;
	}
	return 0;
}

static int
iwn_clock_wait(struct iwn_softc *sc)
{
	int ntries;

	/* Set "initialization complete" bit. */
	IWN_SETBITS(sc, IWN_GP_CNTRL, IWN_GP_CNTRL_INIT_DONE);

	/* Wait for clock stabilization. */
	for (ntries = 0; ntries < 2500; ntries++) {
		if (IWN_READ(sc, IWN_GP_CNTRL) & IWN_GP_CNTRL_MAC_CLOCK_READY)
			return 0;
		DELAY(10);
	}
	dvm_log(sc, "timeout waiting for clock stabilization\n");
	return ETIMEDOUT;
}

static int
iwn_apm_init(struct iwn_softc *sc)
{
	uint32_t reg;
	int error;

	/* Disable L0s exit timer (NMI bug workaround). */
	IWN_SETBITS(sc, IWN_GIO_CHICKEN, IWN_GIO_CHICKEN_DIS_L0S_TIMER);
	/* Don't wait for ICH L0s (ICH bug workaround). */
	IWN_SETBITS(sc, IWN_GIO_CHICKEN, IWN_GIO_CHICKEN_L1A_NO_L0S_RX);

	/* Set FH wait threshold to max (HW bug under stress workaround). */
	IWN_SETBITS(sc, IWN_DBG_HPET_MEM, 0xffff0000);

	/* Enable HAP INTA to move adapter from L1a to L0s. */
	IWN_SETBITS(sc, IWN_HW_IF_CONFIG, IWN_HW_IF_CONFIG_HAP_WAKE_L1A);

	/* Retrieve PCIe Active State Power Management (ASPM). */
	reg = pci_conf_read(sc, sc->sc_cap_off + PCI_PCIE_LCSR);
	/* Workaround for HW instability in PCIe L0->L0s->L1 transition. */
	if (reg & PCI_PCIE_LCSR_ASPM_L1)	/* L1 Entry enabled. */
		IWN_SETBITS(sc, IWN_GIO, IWN_GIO_L0S_ENA);
	else
		IWN_CLRBITS(sc, IWN_GIO, IWN_GIO_L0S_ENA);

	if (sc->hw_type != IWN_HW_REV_TYPE_4965 &&
	    sc->hw_type <= IWN_HW_REV_TYPE_1000)
		IWN_SETBITS(sc, IWN_ANA_PLL, IWN_ANA_PLL_INIT);

	/* Wait for clock stabilization before accessing prph. */
	if ((error = iwn_clock_wait(sc)) != 0)
		return error;

	if ((error = iwn_nic_lock(sc)) != 0)
		return error;
	if (sc->hw_type == IWN_HW_REV_TYPE_4965) {
		/* Enable DMA and BSM (Bootstrap State Machine). */
		iwn_prph_write(sc, IWN_APMG_CLK_EN,
		    IWN_APMG_CLK_CTRL_DMA_CLK_RQT |
		    IWN_APMG_CLK_CTRL_BSM_CLK_RQT);
	} else {
		/* Enable DMA. */
		iwn_prph_write(sc, IWN_APMG_CLK_EN,
		    IWN_APMG_CLK_CTRL_DMA_CLK_RQT);
	}
	DELAY(20);
	/* Disable L1-Active. */
	iwn_prph_setbits(sc, IWN_APMG_PCI_STT, IWN_APMG_PCI_STT_L1A_DIS);
	iwn_nic_unlock(sc);

	return 0;
}

static void
iwn_apm_stop_master(struct iwn_softc *sc)
{
	int ntries;

	/* Stop busmaster DMA activity. */
	IWN_SETBITS(sc, IWN_RESET, IWN_RESET_STOP_MASTER);
	for (ntries = 0; ntries < 100; ntries++) {
		if (IWN_READ(sc, IWN_RESET) & IWN_RESET_MASTER_DISABLED)
			return;
		DELAY(10);
	}
	dvm_log(sc, "timeout waiting for master\n");
}

static void
iwn_apm_stop(struct iwn_softc *sc)
{
	iwn_apm_stop_master(sc);

	/* Reset the entire device. */
	IWN_SETBITS(sc, IWN_RESET, IWN_RESET_SW);
	DELAY(10);
	/* Clear "initialization complete" bit. */
	IWN_CLRBITS(sc, IWN_GP_CNTRL, IWN_GP_CNTRL_INIT_DONE);
}

static int
iwn5000_nic_config(struct iwn_softc *sc)
{
	uint32_t tmp;
	int error;

	if (IWN_RFCFG_TYPE(sc->rfcfg) < 3) {
		IWN_SETBITS(sc, IWN_HW_IF_CONFIG,
		    IWN_RFCFG_TYPE(sc->rfcfg) |
		    IWN_RFCFG_STEP(sc->rfcfg) |
		    IWN_RFCFG_DASH(sc->rfcfg));
	}
	IWN_SETBITS(sc, IWN_HW_IF_CONFIG,
	    IWN_HW_IF_CONFIG_RADIO_SI | IWN_HW_IF_CONFIG_MAC_SI);

	if ((error = iwn_nic_lock(sc)) != 0)
		return error;
	iwn_prph_setbits(sc, IWN_APMG_PS, IWN_APMG_PS_EARLY_PWROFF_DIS);

	if (sc->hw_type == IWN_HW_REV_TYPE_1000) {
		/*
		 * Select first Switching Voltage Regulator (1.32V) to
		 * solve a stability issue related to noisy DC2DC line
		 * in the silicon of 1000 Series.
		 */
		tmp = iwn_prph_read(sc, IWN_APMG_DIGITAL_SVR);
		tmp &= ~IWN_APMG_DIGITAL_SVR_VOLTAGE_MASK;
		tmp |= IWN_APMG_DIGITAL_SVR_VOLTAGE_1_32;
		iwn_prph_write(sc, IWN_APMG_DIGITAL_SVR, tmp);
	}
	iwn_nic_unlock(sc);

	if (sc->sc_flags & IWN_FLAG_INTERNAL_PA) {
		/* Use internal power amplifier only. */
		IWN_WRITE(sc, IWN_GP_DRIVER, IWN_GP_DRIVER_RADIO_2X2_IPA);
	}
	if ((sc->hw_type == IWN_HW_REV_TYPE_6050 ||
	     sc->hw_type == IWN_HW_REV_TYPE_6005) && sc->calib_ver >= 6) {
		/* Indicate that ROM calibration version is >=6. */
		IWN_SETBITS(sc, IWN_GP_DRIVER, IWN_GP_DRIVER_CALIB_VER6);
	}
	if (sc->hw_type == IWN_HW_REV_TYPE_6005)
		IWN_SETBITS(sc, IWN_GP_DRIVER, IWN_GP_DRIVER_6050_1X2);
	if (sc->hw_type == IWN_HW_REV_TYPE_2030 ||
	    sc->hw_type == IWN_HW_REV_TYPE_2000 ||
	    sc->hw_type == IWN_HW_REV_TYPE_135 ||
	    sc->hw_type == IWN_HW_REV_TYPE_105)
		IWN_SETBITS(sc, IWN_GP_DRIVER, IWN_GP_DRIVER_RADIO_IQ_INVERT);
	return 0;
}

/*
 * Take NIC ownership over Intel Active Management Technology (AMT).
 */
static int
iwn_hw_prepare(struct iwn_softc *sc)
{
	int ntries;

	/* Check if hardware is ready. */
	IWN_SETBITS(sc, IWN_HW_IF_CONFIG, IWN_HW_IF_CONFIG_NIC_READY);
	for (ntries = 0; ntries < 5; ntries++) {
		if (IWN_READ(sc, IWN_HW_IF_CONFIG) &
		    IWN_HW_IF_CONFIG_NIC_READY)
			return 0;
		DELAY(10);
	}

	/* Hardware not ready, force into ready state. */
	IWN_SETBITS(sc, IWN_HW_IF_CONFIG, IWN_HW_IF_CONFIG_PREPARE);
	for (ntries = 0; ntries < 15000; ntries++) {
		if (!(IWN_READ(sc, IWN_HW_IF_CONFIG) &
		    IWN_HW_IF_CONFIG_PREPARE_DONE))
			break;
		DELAY(10);
	}
	if (ntries == 15000)
		return ETIMEDOUT;

	/* Hardware should be ready now. */
	IWN_SETBITS(sc, IWN_HW_IF_CONFIG, IWN_HW_IF_CONFIG_NIC_READY);
	for (ntries = 0; ntries < 5; ntries++) {
		if (IWN_READ(sc, IWN_HW_IF_CONFIG) &
		    IWN_HW_IF_CONFIG_NIC_READY)
			return 0;
		DELAY(10);
	}
	return ETIMEDOUT;
}

static int
iwn_hw_init(struct iwn_softc *sc)
{
	int error, chnl, qid;

	/* Clear pending interrupts. */
	IWN_WRITE(sc, IWN_INT, 0xffffffff);

	if ((error = iwn_apm_init(sc)) != 0) {
		dvm_log(sc, "could not power on adapter\n");
		return error;
	}

	/* Select VMAIN power source. */
	if ((error = iwn_nic_lock(sc)) != 0)
		return error;
	iwn_prph_clrbits(sc, IWN_APMG_PS, IWN_APMG_PS_PWR_SRC_MASK);
	iwn_nic_unlock(sc);

	/* Perform adapter-specific initialization. */
	if ((error = iwn5000_nic_config(sc)) != 0)
		return error;

	/* Initialize RX ring. */
	for (int i = 0; i < IWN_RX_RING_COUNT; i++)
		dvm_rx_empty(sc, i);
	if ((error = iwn_nic_lock(sc)) != 0)
		return error;
	IWN_WRITE(sc, IWN_FH_RX_CONFIG, 0);
	IWN_WRITE(sc, IWN_FH_RX_WPTR, 0);
	/* Set physical address of RX ring (256-byte aligned). */
	IWN_WRITE(sc, IWN_FH_RX_BASE, sc->rxq.desc_dma.paddr >> 8);
	/* Set physical address of RX status (16-byte aligned). */
	IWN_WRITE(sc, IWN_FH_STATUS_WPTR, sc->rxq.stat_paddr >> 4);
	/* Enable RX. */
	IWN_WRITE(sc, IWN_FH_RX_CONFIG,
	    IWN_FH_RX_CONFIG_ENA           |
	    IWN_FH_RX_CONFIG_IGN_RXF_EMPTY |	/* HW bug workaround */
	    IWN_FH_RX_CONFIG_IRQ_DST_HOST  |
	    IWN_FH_RX_CONFIG_SINGLE_FRAME  |
	    IWN_FH_RX_CONFIG_RB_TIMEOUT(0x11) | /* about 1/2 msec */
	    IWN_FH_RX_CONFIG_NRBD(IWN_RX_RING_COUNT_LOG));
	iwn_nic_unlock(sc);
	IWN_WRITE(sc, IWN_FH_RX_WPTR, (IWN_RX_RING_COUNT - 1) & ~7);

	if ((error = iwn_nic_lock(sc)) != 0)
		return error;

	/* Initialize TX scheduler. */
	iwn_prph_write(sc, sc->sched_txfact_addr, 0);

	/* Set physical address of "keep warm" page (16-byte aligned). */
	IWN_WRITE(sc, IWN_FH_KW_ADDR, sc->kw_paddr >> 4);

	/* Initialize TX rings. */
	for (qid = 0; qid < sc->ntxqs; qid++) {
		struct iwn_tx_ring *txq = &sc->txq[qid];

		/* Set physical address of TX ring (256-byte aligned). */
		IWN_WRITE(sc, IWN_FH_CBBC_QUEUE(qid),
		    txq->desc_dma.paddr >> 8);
	}
	iwn_nic_unlock(sc);

	/* Enable DMA channels. */
	for (chnl = 0; chnl < sc->ndmachnls; chnl++) {
		IWN_WRITE(sc, IWN_FH_TX_CONFIG(chnl),
		    IWN_FH_TX_CONFIG_DMA_ENA |
		    IWN_FH_TX_CONFIG_DMA_CREDIT_ENA);
	}

	/* Clear "radio off" and "commands blocked" bits. */
	IWN_WRITE(sc, IWN_UCODE_GP1_CLR, IWN_UCODE_GP1_RFKILL);
	IWN_WRITE(sc, IWN_UCODE_GP1_CLR, IWN_UCODE_GP1_CMD_BLOCKED);

	/* Clear pending interrupts. */
	IWN_WRITE(sc, IWN_INT, 0xffffffff);
	/* Enable interrupt coalescing. */
	IWN_WRITE(sc, IWN_INT_COALESCING, 512 / 8);
	/* Enable interrupts. */
	IWN_WRITE(sc, IWN_INT_MASK, sc->int_mask);

	/* _Really_ make sure "radio off" bit is cleared! */
	IWN_WRITE(sc, IWN_UCODE_GP1_CLR, IWN_UCODE_GP1_RFKILL);
	IWN_WRITE(sc, IWN_UCODE_GP1_CLR, IWN_UCODE_GP1_RFKILL);

	/* Enable shadow registers. */
	if (sc->hw_type >= IWN_HW_REV_TYPE_6000)
		IWN_SETBITS(sc, IWN_SHADOW_REG_CTRL, 0x800fffff);

	if ((error = iwn5000_load_firmware(sc)) != 0) {
		dvm_log(sc, "could not load firmware\n");
		return error;
	}
	/* Wait at most one second for firmware alive notification. */
	if ((error = dvm_wait(sc, &sc->alive, 1000)) != 0) {
		dvm_log(sc, "timeout waiting for adapter to initialize\n");
		return error;
	}
	/* Do post-firmware initialization. */
	return iwn5000_post_alive(sc);
}

void
iwn_hw_stop(struct iwn_softc *sc)
{
	int chnl, qid, ntries;

	IWN_WRITE(sc, IWN_RESET, IWN_RESET_NEVO);

	/* Disable interrupts. */
	IWN_WRITE(sc, IWN_INT_MASK, 0);
	IWN_WRITE(sc, IWN_INT, 0xffffffff);
	IWN_WRITE(sc, IWN_FH_INT, 0xffffffff);
	sc->sc_flags &= ~IWN_FLAG_USE_ICT;

	/* Make sure we no longer hold the NIC lock. */
	iwn_nic_unlock(sc);

	/* Stop TX scheduler. */
	/* Stop all DMA channels. */
	if (iwn_nic_lock(sc) == 0) {
		iwn_prph_write(sc, sc->sched_txfact_addr, 0);
		for (chnl = 0; chnl < sc->ndmachnls; chnl++) {
			IWN_WRITE(sc, IWN_FH_TX_CONFIG(chnl), 0);
			for (ntries = 0; ntries < 200; ntries++) {
				if (IWN_READ(sc, IWN_FH_TX_STATUS) &
				    IWN_FH_TX_STATUS_IDLE(chnl))
					break;
				DELAY(10);
			}
		}
		iwn_nic_unlock(sc);
	}

	/* Stop RX ring. */
	iwn_reset_rx_ring(sc, &sc->rxq);

	/* Reset all TX rings. */
	for (qid = 0; qid < sc->ntxqs; qid++)
		iwn_reset_tx_ring(sc, &sc->txq[qid]);

	if (iwn_nic_lock(sc) == 0) {
		iwn_prph_write(sc, IWN_APMG_CLK_DIS,
		    IWN_APMG_CLK_CTRL_DMA_CLK_RQT);
		iwn_nic_unlock(sc);
	}
	DELAY(5);
	/* Power OFF adapter. */
	iwn_apm_stop(sc);
}


/* ---- from here on rewritten for this driver; what is sent to the card and in which order is iwn's ---- */

/* Wait until the card has said so (WHAT), MS milliseconds at the most. Interrupts are not needed for it. The lock is given up meanwhile */
static int
dvm_wait(struct iwn_softc *sc, const bool *what, int ms)
{
	u64 end = rtw_os_now_ns() + (u64)ms * 1000000;
	int i;

	for (i = 0;; i++) {
		dvm_look(sc);
		if (*what)
			return 0;
		if (sc->gone || sc->fatal)
			return EIO;
		if (sc->stopping)
			return ECANCELED;
		if (rtw_os_now_ns() >= end)
			return ETIMEDOUT;
		if (i < 20)
			DELAY(50);
		else
			rtw_os_sleep_us(1000);
	}
}

void
iwn5000_update_sched(struct iwn_softc *sc, int qid, int idx, uint8_t id, uint16_t len)
{
	uint16_t *w = &sc->sched[qid * IWN5000_SCHED_COUNT + idx];

	*w = htole16(id << 12 | (len + 8));
	if (idx < IWN_SCHED_WINSZ)
		*(w + IWN_TX_RING_COUNT) = *w;
}

void
iwn5000_reset_sched(struct iwn_softc *sc, int qid, int idx)
{
	uint16_t *w = &sc->sched[qid * IWN5000_SCHED_COUNT + idx];

	*w = (*w & htole16(0xf000)) | htole16(1);
	if (idx < IWN_SCHED_WINSZ)
		*(w + IWN_TX_RING_COUNT) = *w;
}

static void
iwn_read_eeprom_channels(struct iwn_softc *sc, int n, uint32_t addr)
{
	const struct iwn_chan_band *band = &iwn_bands[n];
	struct iwn_eeprom_chan channels[IWN_MAX_CHAN_PER_BAND];
	uint8_t chan;
	int i, step = 4;

	memset(channels, 0, sizeof channels);
	if (iwn_read_prom_data(sc, addr, channels, band->nchan * sizeof (struct iwn_eeprom_chan)) != 0)
		return;
	for (i = 0; i < band->nchan; i++) {
		if (!(channels[i].flags & IWN_EEPROM_CHAN_VALID))
			continue;
		chan = band->chan[i];
		if (n >= 5) {	/* 40 MHz: the lower half is named */
			if ((sc->chan_flags[chan] & DVM_CH_VALID) && (sc->chan_flags[chan + step] & DVM_CH_VALID)) {
				sc->chan_flags[chan] |= DVM_CH_HT40UP;
				sc->chan_flags[chan + step] |= DVM_CH_HT40DOWN;
			}
			continue;
		}
		if (n > 0) {	/* channels 7, 8, 11 and 12 also exist at 4.9 GHz: not for us */
			if (chan <= 14 || chan > 177)
				continue;
			sc->sc_flags |= IWN_FLAG_HAS_5GHZ;
		}
		sc->chan_flags[chan] |= DVM_CH_VALID;
		if (!(channels[i].flags & IWN_EEPROM_CHAN_ACTIVE))
			sc->chan_flags[chan] |= DVM_CH_PASSIVE;
		if (channels[i].flags & IWN_EEPROM_CHAN_RADAR)
			sc->chan_flags[chan] |= DVM_CH_RADAR | DVM_CH_PASSIVE;
		sc->maxpwr[chan] = channels[i].maxpwr;
	}
}

static int
iwn_read_firmware(struct iwn_softc *sc)
{
	struct iwn_fw_info *fw = &sc->fw;
	int error;

	/* Some PHY calibration commands are firmware-dependent; these are the default values that will be overridden if necessary. */
	sc->reset_noise_gain = IWN5000_PHY_CALIB_RESET_NOISE_GAIN;
	sc->noise_gain = IWN5000_PHY_CALIB_NOISE_GAIN;
	memset(fw, 0, sizeof (*fw));
	if (rtw_os_firmware(sc->fwname, &fw->data, &fw->size) != 0 || !fw->data) {
		dvm_log(sc, "no firmware %s\n", sc->fwname);
		return ENOENT;
	}
	/* (the old format without a table of sections starts with a version, this one with zero) */
	if (fw->size < sizeof (struct iwn_fw_tlv_hdr) || *(const uint32_t *)fw->data != 0) {
		dvm_log(sc, "firmware %s is damaged: %zu bytes\n", sc->fwname, fw->size);
		return EINVAL;
	}
	if ((error = iwn_read_firmware_tlv(sc, fw, 1)) != 0)
		return error;
	if (fw->main.textsz == 0 || fw->main.datasz == 0 || fw->init.textsz == 0 || fw->init.datasz == 0 ||
	    fw->main.textsz > sc->fw_text_maxsz || fw->main.datasz > sc->fw_data_maxsz ||
	    fw->init.textsz > sc->fw_text_maxsz || fw->init.datasz > sc->fw_data_maxsz) {
		dvm_log(sc, "firmware %s: a part is missing or too large\n", sc->fwname);
		return EINVAL;
	}
	return 0;
}

/* In pieces: 256 KB in one piece is not to be had from a system that has run for a while */
static int
iwn5000_load_firmware_section(struct iwn_softc *sc, uint32_t dst, const uint8_t *section, int size)
{
	struct iwn_dma_info *dma = &sc->fw_dma;
	int error;

	for (; size > 0; dst += DVM_RX_CHUNK, section += DVM_RX_CHUNK, size -= DVM_RX_CHUNK) {
		int n = min_t(int, size, DVM_RX_CHUNK);

		memcpy(dma->vaddr, section, n);
		if ((error = iwn_nic_lock(sc)) != 0)
			return error;
		IWN_WRITE(sc, IWN_FH_TX_CONFIG(IWN_SRVC_DMACHNL), IWN_FH_TX_CONFIG_DMA_PAUSE);
		IWN_WRITE(sc, IWN_FH_SRAM_ADDR(IWN_SRVC_DMACHNL), dst);
		IWN_WRITE(sc, IWN_FH_TFBD_CTRL0(IWN_SRVC_DMACHNL), IWN_LOADDR(dma->paddr));
		IWN_WRITE(sc, IWN_FH_TFBD_CTRL1(IWN_SRVC_DMACHNL), IWN_HIADDR(dma->paddr) << 28 | n);
		IWN_WRITE(sc, IWN_FH_TXBUF_STATUS(IWN_SRVC_DMACHNL), IWN_FH_TXBUF_STATUS_TBNUM(1) |
		    IWN_FH_TXBUF_STATUS_TBIDX(1) | IWN_FH_TXBUF_STATUS_TFBD_VALID);
		/* Kick Flow Handler to start DMA transfer. */
		sc->chunk_done = false;
		wmb();
		IWN_WRITE(sc, IWN_FH_TX_CONFIG(IWN_SRVC_DMACHNL), IWN_FH_TX_CONFIG_DMA_ENA | IWN_FH_TX_CONFIG_CIRQ_HOST_ENDTFD);
		iwn_nic_unlock(sc);
		/* Wait at most five seconds for FH DMA transfer to complete. */
		if ((error = dvm_wait(sc, &sc->chunk_done, 5000)) != 0)
			return error;
	}
	return 0;
}

static void
iwn_reset_tx_ring(struct iwn_softc *sc, struct iwn_tx_ring *ring)
{
	int i;

	for (i = 0; i < IWN_TX_RING_COUNT; i++) {
		struct sk_buff *m = ring->data[i].m;
		ring->data[i].m = NULL;
		dvm_tx_free(sc, ring, i);
		if (m)
			dvm_drop_frame(sc, m);
	}
	memset(ring->desc, 0, ring->desc_dma.size);
	sc->agg_queue_mask &= ~(1 << ring->qid);
	ring->queued = ring->cur = ring->read = 0;
	if (ring->qid == DVM_CMD_QUEUE)
		for (i = 0; i < DVM_CMD_BUFS; i++)
			sc->bigcmd_idx[i] = -1;
}

void
dvm_tx_free(struct iwn_softc *sc, struct iwn_tx_ring *ring, int idx)
{
	if (ring->data[idx].buf < 0)
		return;
	sc->txbuf_free[sc->txbufs++] = ring->data[idx].buf;
	ring->data[idx].buf = -1;
}

/*
 * Send a command to the firmware. ASYNC: don't wait for its answer.
 */
int
iwn_cmd(struct iwn_softc *sc, int code, const void *buf, int size, int async)
{
	struct iwn_tx_ring *ring = &sc->txq[DVM_CMD_QUEUE];
	int idx = ring->cur, totlen = 4 + size, big = -1, error;
	struct iwn_tx_desc *desc = &ring->desc[idx];
	struct iwn_tx_cmd *cmd;
	u64 paddr;

	if (sc->gone || sc->fatal)
		return EIO;
	if (ring->queued >= IWN_TX_RING_COUNT - 8)
		return ENOBUFS;
	if (size > (int)sizeof cmd->data) {
		/* Command is too large to fit in a descriptor. */
		if (totlen > MCLBYTES)
			return EINVAL;
		for (big = 0; big < DVM_CMD_BUFS && sc->bigcmd_idx[big] >= 0; big++)
			;
		if (big == DVM_CMD_BUFS)
			return ENOBUFS;
		cmd = (void *)((u8 *)sc->bigcmd_dma.vaddr + big * MCLBYTES);
		paddr = sc->bigcmd_dma.paddr + big * MCLBYTES;
		sc->bigcmd_idx[big] = idx;
	} else {
		cmd = dvm_tx_cmd(ring, idx);
		paddr = ring->data[idx].cmd_paddr;
	}
	cmd->code = code;
	cmd->flags = 0;
	cmd->qid = ring->qid;
	cmd->idx = idx;
	memcpy(cmd->data, buf, size);
	desc->nsegs = 1;
	desc->segs[0].addr = htole32(IWN_LOADDR(paddr));
	desc->segs[0].len = htole16(IWN_HIADDR(paddr) | totlen << 4);
	sc->cmd_done[idx] = false;
	sc->cmd_code[idx] = code;
	ring->queued++;

	/* Update TX scheduler. */
	iwn5000_update_sched(sc, ring->qid, idx, 0, 0);
	/* Kick command ring. */
	ring->cur = (idx + 1) % IWN_TX_RING_COUNT;
	wmb();
	IWN_WRITE(sc, IWN_HBUS_TARG_WRPTR, ring->qid << 8 | ring->cur);
	if (async)
		return 0;
	if ((error = dvm_wait(sc, &sc->cmd_done[idx], 1000)) == ETIMEDOUT) {
		dvm_log(sc, "no answer to command %d\n", code);
		sc->fatal = true;
	}
	return error;
}

static void
dvm_cmd_done(struct iwn_softc *sc, const struct iwn_rx_desc *desc)
{
	struct iwn_tx_ring *ring = &sc->txq[DVM_CMD_QUEUE];
	int i;

	if ((desc->qid & 0xf) != DVM_CMD_QUEUE || sc->cmd_done[desc->idx])
		return;		/* Not a command ack, or one that came twice. */
	sc->cmd_done[desc->idx] = true;
	ring->read = (desc->idx + 1) % IWN_TX_RING_COUNT;	/* (stuck() sees from it that answers come) */
	if (ring->queued > 0)
		ring->queued--;
	for (i = 0; i < DVM_CMD_BUFS; i++)
		if (sc->bigcmd_idx[i] == desc->idx)
			sc->bigcmd_idx[i] = -1;
}

/*
 * Process a CALIBRATION_RESULT notification sent by the initialization
 * firmware on response to a CMD_CALIB_CONFIG command.
 */
static void
iwn5000_rx_calib_results(struct iwn_softc *sc, const struct iwn_phy_calib *calib, int len)
{
	int idx = -1;

	/* Runtime firmware should not send such a notification. */
	if ((sc->sc_flags & IWN_FLAG_CALIB_DONE) || len < (int)sizeof *calib || len > MCLBYTES - 4)
		return;
	switch (calib->code) {
	case IWN5000_PHY_CALIB_DC:
		idx = 0;	/* FreeBSD gives it back on the 6235 too */
		break;
	case IWN5000_PHY_CALIB_LO:
		idx = 1;
		break;
	case IWN5000_PHY_CALIB_TX_IQ:
		idx = 2;
		break;
	case IWN5000_PHY_CALIB_TX_IQ_PERIODIC:	/* the BSDs drop it on these cards; the firmware measured it, so it gets it back like the others */
		idx = 3;
		break;
	case IWN5000_PHY_CALIB_BASE_BAND:
		idx = 4;
		break;
	}
	if (idx == -1)	/* Ignore other results. */
		return;
	if (sc->calibcmd[idx].buf != NULL)
		rtw_os_free(sc->calibcmd[idx].buf, sc->calibcmd[idx].len);
	sc->calibcmd[idx].buf = NULL;
	sc->calibcmd[idx].len = 0;
	if ((sc->calibcmd[idx].buf = rtw_os_alloc(len)) == NULL)
		return;
	sc->calibcmd[idx].len = len;
	memcpy(sc->calibcmd[idx].buf, calib, len);
}

/*
 * Process an RX_STATISTICS or BEACON_STATISTICS firmware notification.
 * The latter is sent by the firmware after each received beacon.
 */
static void
iwn_rx_statistics(struct iwn_softc *sc, const struct iwn_rx_desc *desc, const struct iwn_stats *stats)
{
	struct iwn_calib_state *calib = &sc->calib;

	/* Ignore statistics received during a scan. */
	if (!sc->associated || (sc->sc_flags & IWN_FLAG_SCANNING))
		return;
	sc->calib_cnt = 0;	/* Reset the timer that asks for them. */
	sc->rx_stats_flags = htole32(stats->flags);
	if (stats->general.temp != sc->rawtemp)
		sc->rawtemp = stats->general.temp;
	if (desc->type != IWN_BEACON_STATISTICS)
		return;	/* Reply to a statistics request. */
	sc->noise = iwn_get_noise(&stats->rx.general);
	/* Test that RSSI and noise are present in stats report. */
	if (sc->noise == -127 || letoh32(stats->rx.general.flags) != 1)
		return;
	/*
	 * XXX Differential gain calibration makes the 6005 firmware
	 * crap out, so skip it for now.  This effectively disables
	 * sensitivity tuning as well.
	 */
	if (sc->hw_type == IWN_HW_REV_TYPE_6005)
		return;
	if (calib->state == IWN_CALIB_STATE_ASSOC)
		iwn_collect_noise(sc, &stats->rx.general);
	else if (calib->state == IWN_CALIB_STATE_RUN)
		iwn_tune_sensitivity(sc, &stats->rx);
}

static void
dvm_notification(struct iwn_softc *sc, const struct iwn_rx_desc *desc)	/* its length was looked at by dvm_rx_buffer */
{
	const void *p = desc + 1;
	int len = (int)(letoh32(desc->len) & IWN_RX_DESC_LEN_MASK) - 4;		/* what follows the head */

	if (!(desc->qid & 0x80))	/* Reply to a command. */
		dvm_cmd_done(sc, desc);
	switch (desc->type) {
	case IWN_RX_PHY:
		if (len < (int)sizeof sc->last_rx_stat)
			break;
		memcpy(&sc->last_rx_stat, p, sizeof sc->last_rx_stat);
		sc->last_rx_valid = 1;
		break;
	case IWN_MPDU_RX_DONE: {
		const struct iwn_rx_mpdu *mpdu = p;
		u32 n, flags;
		if (len < (int)sizeof *mpdu + 4 || !sc->last_rx_valid)
			break;
		n = letoh16(mpdu->len);
		if (n > (u32)len - sizeof *mpdu - 4)
			break;
		memcpy(&flags, (const u8 *)(mpdu + 1) + n, 4);
		dvm_got_frame(sc, (const u8 *)(mpdu + 1), n, letoh32(flags));
		break;
	}
	case IWN_RX_COMPRESSED_BA:
		if (len >= (int)sizeof (struct iwn_compressed_ba))
			dvm_got_ba(sc, p);
		break;
	case IWN_TX_DONE:
		if (len >= (int)sizeof (struct iwn5000_tx_stat))
			dvm_got_tx_done(sc, desc, p, len);
		break;
	case IWN_RX_STATISTICS:
	case IWN_BEACON_STATISTICS:
		if (len >= (int)sizeof (struct iwn_stats))
			iwn_rx_statistics(sc, desc, p);
		break;
	case IWN_BEACON_MISSED:
		if (len >= (int)sizeof (struct iwn_beacon_missed))
			dvm_got_beacon_missed(sc, letoh32(((const struct iwn_beacon_missed *)p)->consecutive));
		break;
	case IWN_UC_READY: {
		const struct iwn_ucode_info *uc = p;
		if (len < (int)offsetof(struct iwn_ucode_info, volt))
			break;
		if (letoh32(uc->valid) != 1) {
			dvm_log(sc, "the firmware did not start: %u\n", letoh32(uc->valid));
			sc->fatal = true;
			break;
		}
		/* Save the address of the error log in SRAM. */
		sc->errptr = letoh32(uc->errptr);
		memcpy(&sc->ucode_info, uc, min_t(size_t, len, sizeof sc->ucode_info));
		sc->alive = true;
		break;
	}
	case IWN_STATE_CHANGED:
		if (len >= 4)
			sc->radio_off = letoh32(*(const uint32_t *)p) & 1;
		break;
	case IWN_STOP_SCAN:
		if (sc->sc_flags & IWN_FLAG_SCANNING)
			dvm_got_scan_end(sc);
		break;
	case IWN5000_CALIBRATION_RESULT:
		iwn5000_rx_calib_results(sc, p, len);
		break;
	case IWN5000_CALIBRATION_DONE:
		sc->sc_flags |= IWN_FLAG_CALIB_DONE;
		sc->calib_done = true;
		break;
	}
}

/*
 * The causes of interrupts since the last call: from the table in memory the card writes them to (ICT) once that is on, else from its register.
 */
uint32_t
dvm_causes(struct iwn_softc *sc)
{
	uint32_t r1 = 0, tmp;

	if (sc->sc_flags & IWN_FLAG_USE_ICT) {
		int n = 0;
		tmp = 0;
		while (n++ < (int)IWN_ICT_COUNT && READ_ONCE(sc->ict[sc->ict_cur]) != 0) {
			tmp |= sc->ict[sc->ict_cur];
			sc->ict[sc->ict_cur] = 0;	/* Acknowledge. */
			sc->ict_cur = (sc->ict_cur + 1) % IWN_ICT_COUNT;
		}
		if (tmp == 0xffffffff)	/* Shouldn't happen. */
			tmp = 0;
		else if (tmp & 0xc0000)	/* Workaround a HW bug. */
			tmp |= 0x8000;
		r1 = (tmp & 0xff00) << 16 | (tmp & 0xff);
		if (r1 == 0)
			return 0;
	} else {
		r1 = IWN_READ(sc, IWN_INT);
		if (r1 == 0xffffffff || (r1 & 0xfffffff0) == 0xa5a5a5a0) {
			sc->gone = true;
			return 0;
		}
		if (r1 == 0)
			return 0;
	}
	IWN_WRITE(sc, IWN_INT, r1);
	if (r1 & (IWN_INT_FH_RX | IWN_INT_SW_RX | IWN_INT_RX_PERIODIC))
		IWN_WRITE(sc, IWN_FH_INT, IWN_FH_INT_RX);
	if (r1 & IWN_INT_FH_TX) {
		IWN_WRITE(sc, IWN_FH_INT, IWN_FH_INT_TX);
		sc->chunk_done = true;
	}
	if (r1 & IWN_INT_RF_TOGGLED)
		sc->radio_off = !(IWN_READ(sc, IWN_GP_CNTRL) & IWN_GP_CNTRL_RFKILL);
	if (r1 & IWN_INT_CT_REACHED) {
		dvm_log(sc, "critical temperature reached\n");
		sc->too_hot = true;
	}
	if ((r1 & (IWN_INT_SW_ERR | IWN_INT_HW_ERR)) && !sc->fatal) {
		dvm_log(sc, "the firmware or the card has failed (0x%x)\n", r1);
		iwn_fatal_intr(sc);
		sc->fatal = true;
	}
	if (r1 & IWN_INT_WAKEUP)
		iwn_wakeup_intr(sc);
	return r1;
}

/*
 * One receive buffer. We ask for one packet in each (IWN_FH_RX_CONFIG_SINGLE_FRAME), as OpenBSD does, but take all that are there:
 * a card that packs several would otherwise lose answers without a sign.
 */
static void
dvm_rx_buffer(struct iwn_softc *sc, int i)
{
	const u8 *b = (const u8 *)dvm_rx_buf(sc, i);
	int at = 0;

	while (at < IWN_RBUF_SIZE && !sc->gone) {
		const struct iwn_rx_desc *desc = (const void *)(b + at);
		int len = (int)(letoh32(READ_ONCE(desc->len)) & IWN_RX_DESC_LEN_MASK);	/* without this word itself */

		if (len < 4 || len > IWN_RBUF_SIZE - at - 4)
			break;
		dvm_notification(sc, desc);
		at += (4 + len + DVM_RX_ALIGN - 1) & ~(DVM_RX_ALIGN - 1);
	}
	dvm_rx_empty(sc, i);	/* all of it is done */
}

void
dvm_look(struct iwn_softc *sc)
{
	int budget = 4 * IWN_RX_RING_COUNT;

	if (sc->gone)
		return;
	dvm_causes(sc);
	while (budget > 0 && !sc->gone) {
		u16 hw = letoh16(READ_ONCE(sc->rxq.stat->closed_count)) & 0xfff;
		if (hw >= IWN_RX_RING_COUNT || hw == sc->rxq.cur)
			break;
		rmb();
		while (sc->rxq.cur != hw) {
			dvm_rx_buffer(sc, sc->rxq.cur);
			sc->rxq.cur = (sc->rxq.cur + 1) % IWN_RX_RING_COUNT;
			budget--;
		}
		/* Tell the firmware what we have processed. */
		hw = (hw == 0) ? IWN_RX_RING_COUNT - 1 : hw - 1;
		IWN_WRITE(sc, IWN_FH_RX_WPTR, hw & ~7);
	}
}

/*
 * RXON as sc->rxon says, and what it wipes in the card: the transmit power and, unless it joins, all nodes.
 */
int
dvm_rxon(struct iwn_softc *sc, bool five)
{
	int error;

	if ((error = iwn_cmd(sc, IWN_CMD_RXON, &sc->rxon, sc->rxonsz, 0)) != 0) {
		dvm_log(sc, "RXON command failed\n");
		return error;
	}
	if ((error = iwn5000_set_txpower(sc, 0)) != 0)
		return error;
	if (sc->rxon.filter & htole32(IWN_FILTER_BSS))	/* joined: the nodes stay, and there is no adding one twice */
		return 0;
	return iwn_add_broadcast_node(sc, 0, five ? IWN_RIDX_OFDM6 : IWN_RIDX_CCK1);
}

static int
iwn_config(struct iwn_softc *sc)
{
	uint32_t txmask;
	int error;

	/* Set radio temperature sensor offset. */
	error = sc->hw_type == IWN_HW_REV_TYPE_6005 ? iwn6000_temp_offset_calib(sc) : iwn2000_temp_offset_calib(sc);
	if (error != 0)
		return error;
	/* Configure runtime DC calibration. */
	if (sc->hw_type == IWN_HW_REV_TYPE_6005 && (error = iwn5000_runtime_calib(sc)) != 0)
		return error;
	/* Configure valid TX chains. */
	txmask = htole32(sc->txchainmask);
	if ((error = iwn_cmd(sc, IWN5000_CMD_TX_ANT_CONFIG, &txmask, sizeof txmask, 0)) != 0)
		return error;
	/* Configure bluetooth coexistence. */
	if (sc->sc_flags & IWN_FLAG_ADV_BT_COEX)
		error = iwn_send_advanced_btcoex(sc);
	else
		error = iwn_send_btcoex(sc);
	if (error != 0)
		return error;

	/* Set mode, channel, RX filter and enable RX. */
	memset(&sc->rxon, 0, sizeof (struct iwn_rxon));
	memcpy(sc->rxon.myaddr, sc->myaddr, 6);
	memcpy(sc->rxon.wlap, sc->myaddr, 6);
	sc->rxon.chan = 1;
	sc->rxon.flags = htole32(IWN_RXON_TSF | IWN_RXON_CTS_TO_SELF | IWN_RXON_AUTO | IWN_RXON_24GHZ);
	sc->rxon.mode = IWN_MODE_STA;
	sc->rxon.filter = htole32(IWN_FILTER_MULTICAST);
	sc->rxon.cck_mask = 0x0f;	/* not yet negotiated */
	sc->rxon.ofdm_mask = 0xff;	/* not yet negotiated */
	sc->rxon.ht_single_mask = 0xff;
	sc->rxon.ht_dual_mask = 0xff;
	sc->rxon.ht_triple_mask = 0xff;
	sc->rxon.rxchain = htole16(IWN_RXCHAIN_VALID(sc->rxchainmask) | IWN_RXCHAIN_MIMO_COUNT(sc->nrxchains) |
	    IWN_RXCHAIN_IDLE_COUNT(sc->nrxchains));
	if ((error = dvm_rxon(sc, false)) != 0)
		return error;
	if ((error = iwn_set_critical_temp(sc)) != 0)
		return error;
	/* Set power saving level to CAM during initialization. */
	return iwn_set_pslevel(sc, 0, 0, 0);
}

int
dvm_hw_up(struct iwn_softc *sc)
{
	int error;

	sc->fatal = sc->alive = sc->chunk_done = sc->too_hot = sc->associated = false;
	sc->agg_queue_mask = 0;
	sc->sc_flags &= ~(IWN_FLAG_USE_ICT | IWN_FLAG_SCANNING);
	sc->int_mask = IWN_INT_MASK_DEF;
	if ((error = iwn_hw_prepare(sc)) != 0) {
		dvm_log(sc, "hardware not ready\n");
		return error;
	}
	/* Check that the radio is not disabled by hardware switch. */
	sc->radio_off = !(IWN_READ(sc, IWN_GP_CNTRL) & IWN_GP_CNTRL_RFKILL);
	if (sc->gone)
		return EIO;
	if (sc->radio_off) {
		IWN_WRITE(sc, IWN_INT, 0xffffffff);
		IWN_WRITE(sc, IWN_INT_MASK, IWN_INT_RF_TOGGLED);
		return EPERM;
	}
	if ((error = iwn_read_firmware(sc)) != 0)
		return error;
	if ((error = iwn_hw_init(sc)) != 0) {
		dvm_log(sc, "could not initialize hardware (%d)\n", error);
		return error;
	}
	if ((error = iwn_config(sc)) != 0)
		dvm_log(sc, "could not configure device (%d)\n", error);
	return error;
}

/* ---- the memory ---- */

static int
dvm_dma(struct iwn_softc *sc, struct iwn_dma_info *d, u32 size)
{
	/* more than one page: such memory is below 4 GB, the card reaches 36 bits */
	d->size = max_t(u32, size, 8192);
	d->vaddr = rtw_os_dma_alloc(d->size, &d->paddr, &d->handle);
	if (!d->vaddr)
		return ENOMEM;
	if (d->paddr & 4095 || (d->paddr + d->size) >> 32) {
		dvm_log(sc, "memory at 0x%llx: the card can't use it\n", (unsigned long long)d->paddr);
		return ENOMEM;
	}
	return 0;
}

static void
dvm_undma(struct iwn_softc *sc, struct iwn_dma_info *d)
{
	(void)sc;
	if (d->vaddr)
		rtw_os_dma_free(d->handle);
	d->vaddr = NULL;
}

static int
dvm_memory(struct iwn_softc *sc)
{
	int i, q, error;

	if ((error = dvm_dma(sc, &sc->sched_dma, sc->schedsz)) != 0 || (error = dvm_dma(sc, &sc->misc_dma, 3 * 4096)) != 0 ||
	    (error = dvm_dma(sc, &sc->bigcmd_dma, DVM_CMD_BUFS * MCLBYTES)) != 0 ||
	    (error = dvm_dma(sc, &sc->fw_dma, DVM_RX_CHUNK)) != 0 || (error = dvm_dma(sc, &sc->rxq.desc_dma, IWN_RX_RING_COUNT * 4)) != 0)
		return error;
	sc->sched = sc->sched_dma.vaddr;
	sc->ict = sc->misc_dma.vaddr;
	sc->ict_paddr = sc->misc_dma.paddr;
	sc->kw_paddr = sc->misc_dma.paddr + 4096;
	sc->rxq.stat = (void *)((u8 *)sc->misc_dma.vaddr + 2 * 4096);
	sc->rxq.stat_paddr = sc->misc_dma.paddr + 2 * 4096;
	sc->rxq.desc = sc->rxq.desc_dma.vaddr;
	for (i = 0; i < (int)ARRAY_SIZE(sc->rxq.buf_dma); i++)
		if ((error = dvm_dma(sc, &sc->rxq.buf_dma[i], DVM_RX_CHUNK)) != 0)
			return error;
	for (i = 0; i < IWN_RX_RING_COUNT; i++)
		sc->rxq.desc[i] = htole32((u32)((sc->rxq.buf_dma[i / DVM_RX_PER].paddr + (i % DVM_RX_PER) * IWN_RBUF_SIZE) >> 8));
	for (i = 0; i < (int)ARRAY_SIZE(sc->txbuf_dma); i++)
		if ((error = dvm_dma(sc, &sc->txbuf_dma[i], DVM_RX_CHUNK)) != 0)
			return error;
	for (sc->txbufs = 0; sc->txbufs < DVM_BUFS; sc->txbufs++)
		sc->txbuf_free[sc->txbufs] = sc->txbufs;
	for (q = 0; q < sc->ntxqs; q++) {
		struct iwn_tx_ring *ring = &sc->txq[q];
		ring->qid = q;
		for (i = 0; i < IWN_TX_RING_COUNT; i++)
			ring->data[i].buf = -1;
		if ((error = dvm_dma(sc, &ring->desc_dma, IWN_TX_RING_COUNT * sizeof (struct iwn_tx_desc))) != 0)
			return error;
		ring->desc = ring->desc_dma.vaddr;
		if (q > DVM_CMD_QUEUE && (q < IWN5000_FIRST_AGG_TXQUEUE || q >= IWN5000_FIRST_AGG_TXQUEUE + IWN_NUM_AMPDU_TID))
			continue;	/* never sent on */
		for (i = 0; i < 2; i++)
			if ((error = dvm_dma(sc, &ring->cmd_dma[i], IWN_TX_RING_COUNT / 2 * DVM_CMD_LEN)) != 0)
				return error;
		for (i = 0; i < IWN_TX_RING_COUNT; i++)
			ring->data[i].cmd_paddr = ring->cmd_dma[i >> 7].paddr + (i & 127) * DVM_CMD_LEN;
	}
	for (i = 0; i < DVM_CMD_BUFS; i++)
		sc->bigcmd_idx[i] = -1;
	return 0;
}

void
dvm_hw_free(struct iwn_softc *sc)
{
	int i, q;

	for (i = 0; i < 5; i++) {
		if (sc->calibcmd[i].buf)
			rtw_os_free(sc->calibcmd[i].buf, sc->calibcmd[i].len);
		sc->calibcmd[i].buf = NULL;
	}
	dvm_undma(sc, &sc->sched_dma);
	dvm_undma(sc, &sc->misc_dma);
	dvm_undma(sc, &sc->bigcmd_dma);
	dvm_undma(sc, &sc->fw_dma);
	dvm_undma(sc, &sc->rxq.desc_dma);
	for (i = 0; i < (int)ARRAY_SIZE(sc->rxq.buf_dma); i++)
		dvm_undma(sc, &sc->rxq.buf_dma[i]);
	for (i = 0; i < (int)ARRAY_SIZE(sc->txbuf_dma); i++)
		dvm_undma(sc, &sc->txbuf_dma[i]);
	for (q = 0; q < IWN5000_NTXQUEUES; q++) {
		dvm_undma(sc, &sc->txq[q].desc_dma);
		dvm_undma(sc, &sc->txq[q].cmd_dma[0]);
		dvm_undma(sc, &sc->txq[q].cmd_dma[1]);
	}
}

/* iwn5000_attach(), for the cards of 2011 and 2012 */
static int
dvm_family(struct iwn_softc *sc)
{
	sc->ntxqs = IWN5000_NTXQUEUES;
	sc->first_agg_txq = IWN5000_FIRST_AGG_TXQUEUE;
	sc->ndmachnls = IWN5000_NDMACHNLS;
	sc->broadcast_id = IWN5000_ID_BROADCAST;
	sc->rxonsz = IWN5000_RXONSZ;
	sc->schedsz = IWN5000_SCHEDSZ;
	sc->fw_text_maxsz = IWN5000_FW_TEXT_MAXSZ;
	sc->fw_data_maxsz = IWN5000_FW_DATA_MAXSZ;
	sc->fwsz = IWN5000_FWSZ;
	sc->sched_txfact_addr = IWN5000_SCHED_TXFACT;
	sc->limits = &iwn2000_sensitivity_limits;
	switch (sc->hw_type) {
	case IWN_HW_REV_TYPE_6005:	/* 6235 (and 6205, 6030, 1030, which are not offered to us) */
		sc->limits = &iwn6000_sensitivity_limits;
		sc->fwname = "iwlwifi-6000g2b-6.ucode";
		sc->sc_flags |= IWN_FLAG_ADV_BT_COEX;
		break;
	case IWN_HW_REV_TYPE_2030:
		sc->fwname = "iwlwifi-2030-6.ucode";
		sc->sc_flags |= IWN_FLAG_ADV_BT_COEX;
		break;
	case IWN_HW_REV_TYPE_105:
		sc->fwname = "iwlwifi-105-6.ucode";
		break;
	default:
		dvm_log(sc, "adapter type %d not supported\n", sc->hw_type);
		return ENOTSUP;
	}
	return 0;
}

int
dvm_hw_probe(struct iwn_softc *sc)
{
	uint32_t reg;
	int error;

	/* Clear device-specific "PCI retry timeout" register (41h). */
	reg = pci_conf_read(sc, 0x40);
	if (reg != 0xffffffff && (reg & 0xff00))
		rtw_os_cfg_write(sc->os, 0x40, 4, reg & ~0xff00u);
	reg = IWN_READ(sc, IWN_HW_REV);
	if (reg == 0xffffffff)
		return EIO;
	sc->hw_type = (reg >> 4) & 0x1f;
	if ((error = dvm_family(sc)) != 0)
		return error;
	if ((error = iwn_hw_prepare(sc)) != 0) {
		dvm_log(sc, "hardware not ready\n");
		return error;
	}
	if ((error = iwn_read_eeprom(sc)) != 0 || sc->prom_bad) {
		dvm_log(sc, "could not read the ROM (%d, %d places)\n", error, sc->prom_bad);
		return error ? error : EIO;
	}
	sc->chainmask = sc->txchainmask | sc->rxchainmask;
	sc->ntxchains = hweight8(sc->txchainmask);
	sc->nrxchains = hweight8(sc->rxchainmask);
	if (!sc->ntxchains || !sc->nrxchains || (sc->myaddr[0] & 1) || !(sc->myaddr[0] | sc->myaddr[1] | sc->myaddr[2] | sc->myaddr[3] |
	    sc->myaddr[4] | sc->myaddr[5]) || !((sc->chan_flags[1] | sc->chan_flags[6] | sc->chan_flags[36]) & DVM_CH_VALID)) {
		dvm_log(sc, "the ROM is empty or damaged: antennas %x/%x\n", sc->txchainmask, sc->rxchainmask);
		return EIO;
	}
	return dvm_memory(sc);
}

const struct iwn_rate *
dvm_rate(int ridx)
{
	return &iwn_rates[ridx];
}
