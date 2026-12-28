/*
 * dvm_hw.h: Intel's 2011/2012 Wi-Fi cards (Centrino Wireless-N 105, 2230, Advanced-N 6235 and their close relatives): what the hardware
 * layer (dvm_hw.c, from OpenBSD's iwn(4)) and our driver on top of it (dvm_drv.c) share. The structures' members keep iwn's names.
 *
 * Copyright (c) 2007-2010 Damien Bergamini <damien.bergamini@free.fr>
 * Copyright (c) 2026 the Anathema project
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
#ifndef DVM_HW_H
#define DVM_HW_H
#include "rtw89/rtw89_os.h"

/* ---- what if_iwnreg.h takes from OpenBSD's kernel ---- */
typedef unsigned int u_int;
typedef unsigned char u_char;
typedef uint8_t *caddr_t;
#define htole16(x) ((uint16_t)(x))
#define htole32(x) ((uint32_t)(x))
#define htole64(x) ((uint64_t)(x))
#define letoh16(x) ((uint16_t)(x))
#define letoh32(x) ((uint32_t)(x))
#define letoh64(x) ((uint64_t)(x))
#define le32toh(x) ((uint32_t)(x))
#define IEEE80211_ADDR_LEN 6
#define IEEE80211_TKIP_MICLEN 8
#define IEEE80211_NWID_LEN 32
#define EDCA_NUM_AC 4				/* 0 best effort, 1 background, 2 video, 3 voice */
#define MCLBYTES 2048
#define PCI_MAPREG_START 0x10
#include "dvm/if_iwnreg.h"

#define DVM_BUFS 512				/* frames on their way out: the station code never has more open */
#define DVM_BUF_LEN 2048
#define DVM_RX_CHUNK 32768			/* pieces the system can still give when memory is in pieces */
#define DVM_CMD_BUFS 4				/* commands too long for the ring */
#define DVM_CMD_QUEUE 4

struct iwn_dma_info { void *handle; u64 paddr; void *vaddr; u32 size; };
struct iwn_tx_data { u64 cmd_paddr; struct sk_buff *m; s16 buf; };	/* BUF: in sc->txbuf, or -1 */
struct iwn_tx_ring {
	struct iwn_dma_info desc_dma, cmd_dma[2];
	struct iwn_tx_desc *desc;
	struct iwn_tx_data data[IWN_TX_RING_COUNT];
	int qid, queued, cur, read;
};
struct iwn_rx_ring {
	struct iwn_dma_info desc_dma, buf_dma[IWN_RX_RING_COUNT * IWN_RBUF_SIZE / DVM_RX_CHUNK];
	uint32_t *desc;
	struct iwn_rx_status *stat;
	u64 stat_paddr;
	int cur;
};
struct iwn_calib_state {
	uint8_t state;
#define IWN_CALIB_STATE_INIT 0
#define IWN_CALIB_STATE_ASSOC 1
#define IWN_CALIB_STATE_RUN 2
	u_int nbeacons;
	uint32_t noise[3], rssi[3], ofdm_x1, ofdm_mrc_x1, ofdm_x4, ofdm_mrc_x4, cck_x4, cck_mrc_x4, bad_plcp_ofdm, fa_ofdm, bad_plcp_cck, fa_cck,
		low_fa;
	uint8_t cck_state;
#define IWN_CCK_STATE_INIT 0
#define IWN_CCK_STATE_LOFA 1
#define IWN_CCK_STATE_HIFA 2
	uint8_t noise_samples[20];
	u_int cur_noise_sample;
	uint8_t noise_ref;
	uint32_t energy_samples[10];
	u_int cur_energy_sample;
	uint32_t energy_cck;
};
struct iwn_calib_info { uint8_t *buf; u_int len; };
struct iwn_fw_part { const uint8_t *text; uint32_t textsz; const uint8_t *data; uint32_t datasz; };
struct iwn_fw_info { const u_char *data; size_t size; struct iwn_fw_part init, main, boot; };

#define DVM_CH_VALID 1
#define DVM_CH_PASSIVE 2			/* no sending before somebody was heard there */
#define DVM_CH_RADAR 4
#define DVM_CH_HT40UP 8				/* the lower half of a 40 MHz pair */
#define DVM_CH_HT40DOWN 16

struct iwn_softc {
	void *os;				/* the card, for rtw_os_* */
	void *drv;
	volatile uint8_t *regs;
	bool gone;				/* it answers with ones: taken out, or its power is */
	bool stopping;				/* waits end early */
	u16 pid;
	int sc_cap_off;

	u_int sc_flags;
#define IWN_FLAG_HAS_5GHZ (1 << 0)
#define IWN_FLAG_HAS_OTPROM (1 << 1)
#define IWN_FLAG_CALIB_DONE (1 << 2)
#define IWN_FLAG_USE_ICT (1 << 3)
#define IWN_FLAG_INTERNAL_PA (1 << 4)
#define IWN_FLAG_HAS_11N (1 << 6)
#define IWN_FLAG_ENH_SENS (1 << 7)
#define IWN_FLAG_ADV_BT_COEX (1 << 8)
#define IWN_FLAG_SCANNING (1 << 10)
	uint8_t hw_type;
	const char *fwname;
	const struct iwn_sensitivity_limits *limits;
	int ntxqs, first_agg_txq, agg_queue_mask, ndmachnls;
	uint8_t broadcast_id;
	int rxonsz, schedsz;
	uint32_t fw_text_maxsz, fw_data_maxsz, fwsz;
	uint32_t sched_txfact_addr;

	struct iwn_dma_info sched_dma, misc_dma, fw_dma, bigcmd_dma, txbuf_dma[DVM_BUFS * DVM_BUF_LEN / DVM_RX_CHUNK];
	uint16_t *sched;
	uint32_t sched_base;
	u64 kw_paddr, ict_paddr;
	uint32_t *ict;
	int ict_cur;
	struct iwn_tx_ring txq[IWN5000_NTXQUEUES];
	struct iwn_rx_ring rxq;
	s16 txbuf_free[DVM_BUFS];
	int txbufs;
	s16 bigcmd_idx[DVM_CMD_BUFS];		/* the place in the command ring that uses it, or -1 */

	/* what the card has said, looked at by the waits */
	bool alive, chunk_done, calib_done, cmd_done[IWN_TX_RING_COUNT], fatal, radio_off, too_hot;
	u32 cmd_code[IWN_TX_RING_COUNT];

	int calib_cnt;
	struct iwn_calib_state calib;
	struct iwn_fw_info fw;
	struct iwn_calib_info calibcmd[5];
	uint32_t errptr;
	struct iwn_rx_stat last_rx_stat;
	int last_rx_valid;
	struct iwn_ucode_info ucode_info;
	struct iwn_rxon rxon;
	bool associated;
	uint32_t rx_stats_flags, rawtemp;
	int noise;
	uint32_t prom_base;
	int prom_bad;				/* words that could not be read */
	uint16_t rfcfg;
	uint8_t calib_ver;
	char eeprom_domain[4];
	uint32_t eeprom_crystal;
	int16_t eeprom_temp, eeprom_voltage, eeprom_rawtemp;
	uint8_t myaddr[6];
	uint8_t chan_flags[256];
	int8_t maxpwr[256], enh_maxpwr[35];
	uint8_t reset_noise_gain, noise_gain;
	uint32_t tlv_feature_flags;
	int32_t temp_off;
	uint32_t int_mask;
	uint8_t ntxchains, nrxchains, txchainmask, rxchainmask, chainmask;
};

static inline uint32_t bus_space_read_4(struct iwn_softc *sc, uint32_t reg)
{
	uint32_t v = readl(sc->regs + reg);
	if (v == 0xffffffff && reg == IWN_GP_CNTRL)
		sc->gone = true;		/* this one is never all ones */
	return v;
}

/* A register that is read, changed and written back: one odd answer would stay in the card for good, and it never started again.
 * So the value has to come twice in a row, and all ones is no value; else nothing is written. */
static inline void dvm_change(struct iwn_softc *sc, uint32_t reg, uint32_t clear, uint32_t set)
{
	uint32_t last = 0xffffffff, v;
	for (int i = 0; i < 20; i++, last = v)
		if ((v = bus_space_read_4(sc, reg)) != 0xffffffff && v == last) {
			writel((v & ~clear) | set, sc->regs + reg);
			return;
		}
}

/* ---- dvm_hw.c. All return 0 or an error number (positive, as in BSD) ---- */
int dvm_hw_probe(struct iwn_softc *sc);			/* once: what card is it, its ROM; the memory */
void dvm_hw_free(struct iwn_softc *sc);			/* the card must be quiet */
int dvm_hw_up(struct iwn_softc *sc);			/* firmware loaded and configured */
void iwn_hw_stop(struct iwn_softc *sc);
int iwn_cmd(struct iwn_softc *sc, int code, const void *buf, int size, int async);
void dvm_look(struct iwn_softc *sc);			/* everything the card has reported since */
uint32_t dvm_causes(struct iwn_softc *sc);		/* interrupt causes, taken and cleared */
int dvm_rxon(struct iwn_softc *sc, bool five);		/* RXON with sc->rxon and what must follow it. FIVE: a 5 GHz channel */
int iwn5000_add_node(struct iwn_softc *, struct iwn_node_info *, int);
int iwn_init_sensitivity(struct iwn_softc *);
void iwn_set_led(struct iwn_softc *, uint8_t, uint8_t, uint8_t);
void iwn5000_ampdu_tx_start(struct iwn_softc *, uint8_t tid, uint16_t ssn);
void iwn5000_ampdu_tx_stop(struct iwn_softc *, uint8_t tid, uint16_t ssn);
void iwn5000_update_sched(struct iwn_softc *, int qid, int idx, uint8_t id, uint16_t len);
void iwn5000_reset_sched(struct iwn_softc *, int qid, int idx);
int iwn5000_get_rssi(const struct iwn_rx_stat *);
int iwn_nic_lock(struct iwn_softc *);
void iwn_nic_unlock(struct iwn_softc *);
void dvm_tx_free(struct iwn_softc *sc, struct iwn_tx_ring *ring, int idx);	/* the frame's memory; the frame is the caller's */
const struct iwn_rate *dvm_rate(int ridx);
struct iwn_tx_cmd *dvm_tx_cmd(struct iwn_tx_ring *ring, int idx);		/* where the command or frame head of this place lies */
int iwn5000_set_txpower(struct iwn_softc *, int async);
int iwn_set_pslevel(struct iwn_softc *, int dtim, int level, int async);
uint32_t iwn_prph_read(struct iwn_softc *, uint32_t addr);

/* ---- dvm_drv.c, called by dvm_look() ---- */
void dvm_got_frame(struct iwn_softc *sc, const u8 *frame, u32 len, u32 flags);
void dvm_got_tx_done(struct iwn_softc *sc, const struct iwn_rx_desc *desc, const struct iwn5000_tx_stat *stat, u32 len);
void dvm_got_ba(struct iwn_softc *sc, const struct iwn_compressed_ba *ba);
void dvm_got_scan_end(struct iwn_softc *sc);
void dvm_got_beacon_missed(struct iwn_softc *sc, u32 consecutive);
void dvm_drop_frame(struct iwn_softc *sc, struct sk_buff *m);	/* it was in a ring that is being emptied */
#endif
