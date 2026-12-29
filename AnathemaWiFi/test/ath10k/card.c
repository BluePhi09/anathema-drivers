/*
 * card.c: a made-up QCA6174/QCA9377 for the host tests: registers, eight copy engines with their rings, the boot loader's messages, HTC with
 * credits, the firmware's messages (WMI-TLV) and data path (HTT, reception in order). It finds the driver's memory by bus address only and
 * complains about everything it can't make sense of. What it answers comes from our reading of the driver, not from a card: a test passed
 * here says that driver and station fit together, and nothing about a real card.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define SENT_EXTERN
#include "../host/unset.h"
#include "core.h"
#include "hw.h"
#include "ce.h"
#include "bmi.h"
#include "htc.h"
#include "htt.h"
#include "rx_desc.h"
#include "wmi.h"
#include "wmi-tlv.h"
#include "targaddrs.h"
#include "pci.h"
#include "card.h"
#include "../rtw89/os_host.h"
#include "../../src/crypto/ccmp.h"
int printf(const char *, ...); char *getenv(const char *);
/* the version of the messages, as the driver must accept it (written out: a wrong constant must not agree with itself) */
#define ABI_VER0 0x01000000
#define ABI_NS0 0x5f414351
#define ABI_NS1 0x00004c4d
unsigned card_faults;
#define SAY(f, ...) do { static int say = -1; if (say < 0) say = getenv("CARD_SAY") != NULL; if (say) printf("  card: " f "\n", ##__VA_ARGS__); } while (0)
#define FAULT(f, ...) do { if (card_faults++ < 30) printf("card: " f "\n", ##__VA_ARGS__); } while (0)

const struct card_type *card_type;
struct card_sent card_sent[SENT]; uint32_t card_nsent;
struct card_switches card_sw; struct card_count card_n;
uint8_t card_key[4][16]; uint32_t card_key_len[4]; uint8_t card_key_peer[4][6];
uint8_t card_mac[6] = { 0x00, 0x03, 0x7f, 0x12, 0x34, 0x56 }; const uint8_t *card_beacon; uint32_t card_beacon_len, card_beacon_freq = 5180;

/* ---- registers, by number ---- */
#define RTC_STATE 0x80000
#define SOC_WAKE 0x80004
#define GLOBAL_RESET 0x80008
#define SOC_RESET 0x800
#define CHIP_ID 0x8f0
#define IRQ_ENABLE 0x3a008
#define IRQ_CAUSE 0x3a00c
#define IRQ_CLEAR 0x3a014
#define CORE_CTRL 0x3a000
#define FW_IND 0x3a028
#define CE_SUM 0x34000
#define CE(n) (0x34400 + 0x400 * (n))
enum { SR = 0, SRN = 4, DR = 8, DRN = 0xc, IE = 0x2c, IS = 0x30, SW = 0x3c, DW = 0x40, SRRI = 0x44, DRRI = 0x48 };
static u32 regs[0x90000 / 4];
#define R(a) regs[(a) / 4]
static u8 dram[0x100000], iram[0x100000];		/* the processor's memory from 0x400000 on, and from 0 on */
#define HI 0x800
#define STATE 0x9000
#define PIPES 0x9100
#define SVC 0x9400
#define BOARD 0xa000
#define DUMP 0x9800
static bool msi, up, booting;
static int init_reads;

/* ---- messages on their way up ---- */
#define QUEUE 1024
static struct up { u8 pipe, delay; u16 len; u8 d[2300]; } q[QUEUE]; static u32 q_in, q_out;
static int credits, credits_back; static u8 ep_htt, ep_wmi, wmi_in, wmi_out, htt_in, htt_out;	/* and the engines, as the driver's table says */
static struct { bool on; u32 base, shadow, len, bufsize, rd; } rx;
static struct { bool on; u32 vdev, id, req, at, n, freq[64], wait; } scan;
static struct { bool used, pmf; u8 addr[6]; } peer[16];		/* PMF: the driver said so with the association */
uint32_t card_running(void) { return up; }

static void forget(void)
{
	for (int i = 0; i < 8; i++) memset(&R(CE(i)), 0, 0x400);
	up = booting = msi = false; q_in = q_out = 0; memset(&rx, 0, sizeof rx); memset(&scan, 0, sizeof scan); memset(peer, 0, sizeof peer);
	credits = credits_back = 0; ep_htt = ep_wmi = 0xff;
	memset(card_key_len, 0, sizeof card_key_len);
}
static void put32(u32 at, u32 v) { put_unaligned_le32(v, dram + at); }
static void cpu_reset(void)
{
	forget(); card_n.resets++;
	memset(dram, 0, sizeof dram);
	put32(HI + offsetof(struct host_interest, hi_interconnect_state), 0x400000 + STATE);
	put32(STATE, 0x400000 + PIPES); put32(STATE + 4, 0x400000 + SVC);
	put32(HI + offsetof(struct host_interest, hi_board_data), 0x400000 + BOARD);
	put32(HI + offsetof(struct host_interest, hi_failure_state), 0x400000 + DUMP);
	put32(DUMP, 0x400000 + DUMP + 16);
	R(CORE_CTRL) = 2; R(FW_IND) = 0; R(IRQ_CAUSE) = 0; init_reads = card_sw.crash_loop ? 1 << 30 : 3;
}
void card_power_on(void) { memset(regs, 0, sizeof regs); R(CHIP_ID) = card_type->chip_id; cpu_reset(); card_sw = (struct card_switches){ 0 };
	for (int n = 0; n < 8; n++) { R(CE(n) + SR) = R(CE(n) + DR) = 0xe0000000u + 0x1000u * (u32)n; R(CE(n) + SRN) = R(CE(n) + DRN) = 32; }	/* where the last system had its rings */
}

static void raise(int n) { R(CE(n) + IS) |= 1; if (R(CE(n) + IE) & 1) msi = true; }
static u32 summary(void) { u32 s = 0; for (int i = 0; i < 8; i++) if (R(CE(i) + IS) & R(CE(i) + IE) & 1) s |= 256u << i; return s; }
bool card_irq(void) { bool r = msi && !card_sw.mute && !card_sw.gone; msi = false; card_n.irqs += r; return r; }
void card_crash(void)
{
	card_n.crashes++; up = false; q_in = q_out = 0; memset(&scan, 0, sizeof scan);
	for (int i = 0; i < 60; i++) put32(DUMP + 16 + 4 * (u32)i, 0xdead0000u + (u32)i);
	R(FW_IND) |= 1; R(IRQ_CAUSE) |= 0x400; msi = true;
}

/* memory seen by the copy engines: the machine's by bus address, the card's through a window */
static u8 *ce_mem(u32 a, u32 n, const char *what)
{
	u8 *p;
	if (a >> 21 == (R(CORE_CTRL) & 0x7ff) && (a & 0xfffff) + n <= sizeof dram) return (a & 0x100000 ? dram : iram) + (a & 0xfffff);
	if (!host_master) { FAULT("%s: %u bytes at %x without the bus", what, n, a); return NULL; }
	if (!(p = host_dma(a, n))) FAULT("%s: %u bytes at %x are no memory of the driver", what, n, a);
	return p;
}
static struct ce_desc *ring(int n, u32 base, u32 num, u32 at)
{
	if (!R(CE(n) + num) || (R(CE(n) + num) & (R(CE(n) + num) - 1))) { FAULT("engine %d: a ring of %u", n, R(CE(n) + num)); return NULL; }
	if (!host_master) { FAULT("engine %d: started without the bus", n); return NULL; }
	struct ce_desc *d = (void *)host_dma(R(CE(n) + base) + 8 * at, 8);
	if (!d) FAULT("engine %d: ring %x is no memory of the driver", n, R(CE(n) + base));
	return d;
}
static u32 odd_seed = 1; void card_seed(u32 s) { odd_seed = s; }
static u32 odd_rnd(u32 n) { odd_seed = odd_seed * 1103515245 + 12345; return n ? (odd_seed >> 8 & 0xffffff) % n : 0; }
/* into the next buffer of engine N; false: none there */
static bool give(int n, const u8 *p, u32 len)
{
	u32 at = R(CE(n) + DRRI); struct ce_desc *d; u8 *to;
	if (!R(CE(n) + DR) || at == R(CE(n) + DW) || !(d = ring(n, DR, DRN, at))) { SAY("engine %d: no room for %u bytes: ring %x of %u, %u of %u", n, len, R(CE(n) + DR), R(CE(n) + DRN), at, R(CE(n) + DW)); return false; }
	if (up && len > get_unaligned_le32(dram + PIPES + 24 * (u32)n + 12)) FAULT("engine %d: %u bytes, more than the driver allowed", n, len);
	if (!(to = ce_mem(le32_to_cpu(d->addr), len, "reception"))) return false;
	memcpy(to, p, len);
	if (up && card_sw.odd && odd_rnd(card_sw.odd) == 0) {	/* 1 to 4 bytes or a whole word of ones, anywhere, most of all near the front */
		u32 k = odd_rnd(4) ? odd_rnd(min(len, 64u)) : odd_rnd(len);
		if (odd_rnd(4) == 0) for (u32 i = k & ~3u; i < len && i < (k & ~3u) + 4; i++) to[i] = 0xff;
		else for (u32 i = 1 + odd_rnd(4); i; i--, k = odd_rnd(min(len, 64u))) to[k] = (u8)odd_rnd(256);
	}
	if (up && card_sw.odd && odd_rnd(card_sw.odd * 2) == 0) len = odd_rnd(3) ? odd_rnd(len + 1) : odd_rnd(0x10000);
	d->nbytes = cpu_to_le16(len);
	R(CE(n) + DRRI) = (at + 1) & (R(CE(n) + DRN) - 1);
	SAY("engine %d gives %u bytes at %u: %02x %02x %02x %02x | %08x", n, len, at, p[0], p[1], p[2], p[3], len >= 12 ? get_unaligned_le32(p + 8) : 0);
	raise(n);
	return true;
}

/* ---- HTC, and what the firmware says ---- */
static void htc_up(int pipe, u8 eid, const void *p, u32 len)
{
	struct up *u = &q[q_in % QUEUE]; struct ath10k_htc_hdr *h = (void *)u->d; u32 tr = 0;
	if (q_in - q_out == QUEUE) { FAULT("no room for the firmware's messages"); return; }
	memset(h, 0, sizeof *h); memcpy(h + 1, p, len);
	if (credits_back && pipe == wmi_in && eid == ep_wmi) {		/* credits go home at the end of whatever is sent next */
		u8 *t = u->d + sizeof *h + len; tr = 8;
		memset(t, 0, 8); t[0] = 1; t[1] = 4; t[4] = ep_wmi; t[5] = (u8)credits_back;
		h->flags |= 2; h->trailer_len = 8; credits += credits_back; credits_back = 0;
	}
	h->eid = eid; h->len = cpu_to_le16(len + tr);
	u->pipe = (u8)pipe; u->len = (u16)(sizeof *h + len + tr); u->delay = card_sw.slow ? 40 : 2; q_in++;
}
static void htt_up(const void *p, u32 len) { htc_up(htt_in, ep_htt, p, len); }
void card_htt(const void *p, u32 len) { htt_up(p, len); }
const struct card_msg card_msg = { HTT_TLV_T2H_MSG_TYPE_RX_IND, HTT_TLV_T2H_MSG_TYPE_RX_FRAG_IND, HTT_TLV_T2H_MSG_TYPE_TX_COMPL_IND, HTT_TLV_T2H_MSG_TYPE_PKTLOG };
void card_counts_sendings(void *ar) { set_bit(WMI_SERVICE_PEER_STATS, ((struct ath10k *)ar)->wmi.svc_map); }
u32 card_odd(const void *ar) { return ((const struct ath10k *)ar)->htt.rx_odd; }
u32 card_waiting(const void *ar) { return (u32)atomic_read(&((struct ath10k *)ar)->htt.num_mpdus_ready); }
static void wmi_up(u32 id, u16 tag, const void *p, u32 len, u16 tag2, const void *p2, u32 len2)
{
	u8 b[2048]; struct wmi_tlv *t = (void *)(b + 4);
	put_unaligned_le32(id, b); t->tag = cpu_to_le16(tag); t->len = cpu_to_le16(len); memcpy(t->value, p, len); len += 8;
	if (tag2) { t = (void *)(b + len); t->tag = cpu_to_le16(tag2); t->len = cpu_to_le16(ALIGN(len2, 4)); memset(t->value, 0, ALIGN(len2, 4)); memcpy(t->value, p2, len2); len += 4 + ALIGN(len2, 4); }
	htc_up(wmi_in, ep_wmi, b, len);
}
static void service_ready(void)
{
	struct { u8 id[4]; struct wmi_tlv t1; struct wmi_tlv_svc_rdy_ev ev; struct wmi_tlv t2; struct hal_reg_capabilities reg; struct wmi_tlv t3; __le32 map[64]; struct wmi_tlv t4, t5; struct wlan_host_mem_req req; } __packed m;
	static const u16 has[] = { WMI_TLV_SERVICE_RX_FULL_REORDER, WMI_TLV_SERVICE_STA_PWRSAVE };	/* (no management frames by WMI: none of the firmware files has that) */
	memset(&m, 0, sizeof m);
	m.id[0] = (u8)WMI_TLV_SERVICE_READY_EVENTID; put_unaligned_le32(WMI_TLV_SERVICE_READY_EVENTID, m.id);
	m.t1.tag = cpu_to_le16(WMI_TLV_TAG_STRUCT_SERVICE_READY_EVENT); m.t1.len = cpu_to_le16(sizeof m.ev);
	m.ev.abi.abi_ver0 = cpu_to_le32(ABI_VER0); m.ev.abi.abi_ver_ns0 = cpu_to_le32(ABI_NS0); m.ev.abi.abi_ver_ns1 = cpu_to_le32(ABI_NS1);
	m.ev.phy_capability = cpu_to_le32(WHAL_WLAN_11G_CAPABILITY | WHAL_WLAN_11A_CAPABILITY); m.ev.num_rf_chains = cpu_to_le32(2);
	m.ev.ht_cap_info = cpu_to_le32(WMI_HT_CAP_ENABLED | WMI_HT_CAP_HT20_SGI); m.ev.vht_supp_mcs = cpu_to_le32(0xfffa); m.ev.vht_cap_info = cpu_to_le32(0x338001b2);
	m.ev.hw_max_tx_power = cpu_to_le32(63);
	m.t2.tag = cpu_to_le16(WMI_TLV_TAG_STRUCT_HAL_REG_CAPABILITIES); m.t2.len = cpu_to_le16(sizeof m.reg);
	m.reg.eeprom_rd = cpu_to_le32(0x6c); m.reg.low_2ghz_chan = cpu_to_le32(2312); m.reg.high_2ghz_chan = cpu_to_le32(2732); m.reg.low_5ghz_chan = cpu_to_le32(4912); m.reg.high_5ghz_chan = cpu_to_le32(6100);
	m.t3.tag = cpu_to_le16(WMI_TLV_TAG_ARRAY_UINT32); m.t3.len = cpu_to_le16(sizeof m.map);
	for (u32 i = 0; i < ARRAY_SIZE(has); i++) m.map[has[i] / 4] |= cpu_to_le32(1u << has[i] % 4);	/* (four to a word: so the driver reads it) */
	m.t4.tag = cpu_to_le16(WMI_TLV_TAG_ARRAY_STRUCT);
	if (card_sw.wants.says) {
		m.ev.num_mem_reqs = cpu_to_le32(card_sw.wants.says); m.t4.len = cpu_to_le16(sizeof m.t5 + sizeof m.req);
		m.t5.tag = cpu_to_le16(WMI_TLV_TAG_STRUCT_WLAN_HOST_MEM_REQ); m.t5.len = cpu_to_le16(sizeof m.req);
		m.req.req_id = cpu_to_le32(1); m.req.num_units = cpu_to_le32(card_sw.wants.units); m.req.unit_size = cpu_to_le32(card_sw.wants.size);
	}
	htc_up(wmi_in, ep_wmi, &m, card_sw.wants.says ? sizeof m : offsetof(typeof(m), t5));
}
static void mgmt_up(uint32_t freq, const u8 *f, u32 len, u32 status)
{
	struct wmi_tlv_mgmt_rx_ev e = { 0 };
	e.channel = cpu_to_le32(freq >= 5000 ? (freq - 5000) / 5 : (freq - 2407) / 5); e.snr = cpu_to_le32(40); e.rate = cpu_to_le32(60); e.phy_mode = 0; e.buf_len = cpu_to_le32(len);
	e.status = cpu_to_le32(status);
	wmi_up(WMI_TLV_MGMT_RX_EVENTID, WMI_TLV_TAG_STRUCT_MGMT_RX_HDR, &e, sizeof e, WMI_TLV_TAG_ARRAY_BYTE, f, len);
}
void card_beacon_now(uint32_t freq)
{
	if (!up || !card_beacon || q_in - q_out > QUEUE / 2) return;
	mgmt_up(freq, card_beacon, card_beacon_len, 0);
}
/* the key under which management frames from and to ADDR go: the pairwise one, if the driver said that this peer protects them */
static const u8 *mgmt_key(const u8 *addr)
{
	for (int i = 1; i < 16; i++)
		if (peer[i].used && peer[i].pmf && !memcmp(peer[i].addr, addr, 6) && card_key_len[0] == 16 && !memcmp(card_key_peer[0], addr, 6)) return card_key[0];
	return NULL;
}
/* Any management frame from the air, without its check sum. A protected one for us is opened with that key; header, packet number, protected
 * bit and code stay where they are. A wrong code is told (FAILED: this one's, whatever it is), and what came out goes up all the same.
 * Without a key it can't be opened, and that is told too */
void card_hears_mgmt(uint32_t freq, const uint8_t *p, uint32_t len, bool failed)
{
	u8 f[1600]; u32 status = 0;
	if (!up || q_in - q_out > QUEUE / 2) return;
	if (len > sizeof f || len < 24) { FAULT("the air brings a management frame of %u bytes", len); return; }
	memcpy(f, p, len);
	if (f[1] & 0x40 && !(f[4] & 1)) {
		const u8 *key = mgmt_key(f + 10);
		if (!key) status = WMI_RX_STATUS_ERR_DECRYPT;
		else if (len < 40 || !anx_ccmp_mgmt_open(key, f, len) || failed) status = WMI_RX_STATUS_ERR_MIC;
	}
	mgmt_up(freq, f, len, status);
}
/* the firmware has missed too many beacons of the network it is in; it says so once, not again and again */
void card_ap_gone(void)
{
	struct wmi_tlv_roam_ev e = { .vdev_id = 0, .reason = cpu_to_le32(WMI_ROAM_REASON_BEACON_MISS), .rssi = 0 };
	wmi_up(WMI_TLV_ROAM_EVENTID, WMI_TLV_TAG_STRUCT_ROAM_EVENT, &e, sizeof e, 0, NULL, 0);
}
static void scan_says(u32 what, u32 why, u32 freq)
{
	struct wmi_scan_event e = { cpu_to_le32(what), cpu_to_le32(why), cpu_to_le32(freq), cpu_to_le32(scan.req), cpu_to_le32(scan.id), cpu_to_le32(scan.vdev) };
	wmi_up(WMI_TLV_SCAN_EVENTID, WMI_TLV_TAG_STRUCT_SCAN_EVENT, &e, sizeof e, 0, NULL, 0);
}
/* The driver has marked a management frame as protected: header, packet number, the body in clear and eight empty bytes. Body and code are
 * the firmware's work. false: that can't go out */
static bool seal(u8 *f, u32 len)
{
	static const u8 none[8]; const u8 *key = mgmt_key(f + 4); u64 pn = 0; u32 sub = f[0] & 0xfc;
	static const u8 at[6] = { 31, 30, 29, 28, 25, 24 };
	if (sub != 0xa0 && sub != 0xc0 && sub != 0xd0) { FAULT("a protected frame of kind %02x", sub); return false; }
	if (len <= 40 || f[27] != 0x20) { FAULT("a protected management frame of %u bytes without a packet number", len); return false; }
	if (memcmp(f + len - 8, none, 8)) { FAULT("no room for the code of a protected management frame"); return false; }
	if (!key) { FAULT("a protected management frame to a peer without a key or without protection"); return false; }
	for (int i = 0; i < 6; i++) pn = pn << 8 | f[at[i]];
	f[1] &= ~0x40; memmove(f + 24, f + 32, len - 40);
	return anx_ccmp_mgmt_seal(key, pn, f, len - 16) == len;
}
static void on_air(bool mgmt, u8 mode, u8 tid, u8 flags0, const u8 *p, u32 len)
{
	struct card_sent *s = &card_sent[card_nsent % SENT];
	if (len > sizeof s->d) { FAULT("a frame of %u bytes", len); return; }
	s->mgmt = mgmt; s->len = len; s->mode = mode; s->tid = tid; s->flags0 = flags0; memcpy(s->d, p, len);
	if (mgmt && p[1] & 0x40 && !seal(s->d, len)) return;
	card_nsent++;
}
static const u8 *tlv(const u8 *p, u32 len, u16 tag, int skip, u32 *n)
{
	while (len >= 4) {
		const struct wmi_tlv *t = (const void *)p; u32 l = le16_to_cpu(t->len);
		if (l + 4 > len) { FAULT("a command's part of %u bytes, %u are left", l, len); return NULL; }
		if (le16_to_cpu(t->tag) == tag && !skip--) { *n = l; return t->value; }
		p += 4 + l; len -= 4 + l;
	}
	return NULL;
}
static void wmi_down(const u8 *p, u32 len)
{
	u32 id = get_unaligned_le32(p) & 0xffffff, n = 0, m = 0; const u8 *c = p + 8, *x;
	card_n.wmi++; p += 4; len -= 4;
	if (len && !tlv(p, len, 0xffff, 0, &n) && card_sw.hung) return;
	switch (id) {
	case WMI_TLV_INIT_CMDID: {
		struct wmi_tlv_rdy_ev e = { 0 };
		memcpy(e.mac_addr.addr, card_mac, 6);
		if (!card_sw.no_ready) wmi_up(WMI_TLV_READY_EVENTID, WMI_TLV_TAG_STRUCT_READY_EVENT, &e, sizeof e, 0, NULL, 0);
		break; }
	case WMI_TLV_ECHO_CMDID: card_n.echo++; wmi_up(WMI_TLV_ECHO_EVENTID, WMI_TLV_TAG_STRUCT_ECHO_EVENT, c, 4, 0, NULL, 0); break;
	case WMI_TLV_VDEV_START_REQUEST_CMDID: {
		struct wmi_vdev_start_response_event e = { ((const __le32 *)c)[0], ((const __le32 *)c)[1], 0, 0 };
		wmi_up(WMI_TLV_VDEV_START_RESP_EVENTID, WMI_TLV_TAG_STRUCT_VDEV_START_RESPONSE_EVENT, &e, sizeof e, 0, NULL, 0); break; }
	case WMI_TLV_VDEV_STOP_CMDID: wmi_up(WMI_TLV_VDEV_STOPPED_EVENTID, WMI_TLV_TAG_STRUCT_VDEV_STOPPED_EVENT, c, 4, 0, NULL, 0); break;
	case WMI_TLV_PEER_CREATE_CMDID:
		for (u32 i = 1; i < 16; i++) if (!peer[i].used) {
			struct { u8 type; struct htt_rx_peer_map m; } __packed e = { HTT_TLV_T2H_MSG_TYPE_PEER_MAP, { .vdev_id = c[0], .peer_id = cpu_to_le16(i) } };
			peer[i].used = true; peer[i].pmf = false; memcpy(peer[i].addr, c + 4, 6); memcpy(e.m.addr, c + 4, 6); card_n.peers++; htt_up(&e, sizeof e); break;
		}
		break;
	case WMI_TLV_PEER_DELETE_CMDID:
		for (u32 i = 1; i <= 16; i++) {
			if (i == 16) { FAULT("a peer that isn't there is deleted"); break; }
			if (peer[i].used && !memcmp(peer[i].addr, c + 4, 6)) { u8 e[4] = { HTT_TLV_T2H_MSG_TYPE_PEER_UNMAP, 0, (u8)i, 0 }; peer[i].used = false; htt_up(e, 4); break; }
		}
		break;
	case WMI_TLV_PEER_ASSOC_CMDID: {
		const struct wmi_tlv_peer_assoc_cmd *a = (const void *)c;
		for (int i = 1; i < 16; i++) if (peer[i].used && !memcmp(peer[i].addr, a->mac_addr.addr, 6)) peer[i].pmf = le32_to_cpu(a->flags) & WMI_TLV_PEER_PMF;
		break; }
	case WMI_TLV_VDEV_INSTALL_KEY_CMDID: {
		const struct wmi_vdev_install_key_cmd *k = (const void *)c; u32 i = le32_to_cpu(k->key_idx) & 3; bool found = false;
		x = tlv(p, len, WMI_TLV_TAG_ARRAY_BYTE, 0, &m);
		for (int j = 1; j < 16; j++) found |= peer[j].used && !memcmp(peer[j].addr, k->peer_macaddr.addr, 6);
		if (!found) FAULT("a key for a peer that isn't there");
		card_n.keys++; card_key_len[i] = le32_to_cpu(k->key_cipher) == 4 ? min_t(u32, le32_to_cpu(k->key_len), 16) : 0;
		if (x) memcpy(card_key[i], x, min_t(u32, m, 16));
		memcpy(card_key_peer[i], k->peer_macaddr.addr, 6);
		/* its word that the key is in comes on the data path */
		struct { u8 type; struct htt_security_indication i; } __packed e = { HTT_TLV_T2H_MSG_TYPE_SEC_IND, { .flags = 6 } };
		for (int j = 1; j < 16; j++) if (peer[j].used && !memcmp(peer[j].addr, k->peer_macaddr.addr, 6)) e.i.peer_id = cpu_to_le16(j);
		if (!card_sw.no_key_word) htt_up(&e, sizeof e);
		break; }
	case WMI_TLV_START_SCAN_CMDID:
		if (!(x = tlv(p, len, WMI_TLV_TAG_ARRAY_BYTE, 0, &m)) || m < 20) FAULT("a scan with %u bytes of elements", m);
		x = tlv(p, len, WMI_TLV_TAG_ARRAY_UINT32, 0, &m);
		if (scan.on) FAULT("a scan while one runs");
		memset(&scan, 0, sizeof scan); scan.on = true; card_n.scans++;
		scan.id = get_unaligned_le32(c); scan.req = get_unaligned_le32(c + 4); scan.vdev = get_unaligned_le32(c + 8); scan.n = min_t(u32, m / 4, 64);
		if (x) memcpy(scan.freq, x, scan.n * 4);
		scan_says(WMI_SCAN_EVENT_STARTED, WMI_SCAN_REASON_COMPLETED, 0); break;
	case WMI_TLV_STOP_SCAN_CMDID: if (scan.on) { scan_says(WMI_SCAN_EVENT_COMPLETED, WMI_SCAN_REASON_CANCELLED, 0); scan.on = false; } break;
	case WMI_TLV_PDEV_SUSPEND_CMDID: { struct { __le16 id; } __packed e = { cpu_to_le16(ATH10K_HTC_MSG_SEND_SUSPEND_COMPLETE) }; htc_up(1, 0, &e, 2); break; }
	}
}
static void htt_down(const u8 *p, u32 len)
{
	card_n.htt++;
	switch (p[0]) {
	case HTT_H2T_MSG_TYPE_VERSION_REQ: { u8 e[4] = { HTT_TLV_T2H_MSG_TYPE_VERSION_CONF, 1, 3, 0 }; htt_up(e, 4); break; }
	case HTT_H2T_MSG_TYPE_RX_RING_CFG: {
		const struct htt_rx_ring_setup_ring32 *r = (const void *)(p + 4);
		rx.shadow = le32_to_cpu(r->fw_idx_shadow_reg_paddr); rx.base = le32_to_cpu(r->rx_ring_base_paddr); rx.len = le16_to_cpu(r->rx_ring_len); rx.bufsize = le16_to_cpu(r->rx_ring_bufsize);
		if (le16_to_cpu(r->offsets.msdu_payload_offset) * 4 != offsetof(struct htt_rx_desc_v1, msdu_payload)) FAULT("the frame lies at %u", le16_to_cpu(r->offsets.msdu_payload_offset) * 4);
		if (p[1] != 1 || !rx.len || rx.len & (rx.len - 1)) FAULT("%u receive rings of %u", p[1], rx.len);
		rx.rd = 0; rx.on = true; card_n.rx_buffers = 0; break; }
	case HTT_H2T_MSG_TYPE_TX_FRM: {
		const struct htt_data_tx_desc *d = (const void *)(p + 1);
		u8 mode = d->flags0 >> 5, *f = NULL, tid = (u8)(le16_to_cpu(d->flags1) >> 6 & 0x1f); u32 n = le16_to_cpu(d->len), at = le32_to_cpu(d->frags_paddr);
		if (mode == 3) f = ce_mem(at, n, "management frame");
		else { const __le32 *g = (const void *)ce_mem(at, 16, "frame list"); if (g) { sentLook("frame list", g, 16); if (le32_to_cpu(g[1]) != n || g[2]) FAULT("a frame of %u in a piece of %u", n, le32_to_cpu(g[1])); f = ce_mem(le32_to_cpu(g[0]), n, "frame"); } }
		if (!f) break;
		sentLook(mode == 3 ? "management frame" : "frame", f, n);
		on_air(mode == 3, mode, tid, d->flags0, f, n);
		if (card_sw.lose_reports) { card_n.lost++; break; }
		u8 e[8] = { HTT_TLV_T2H_MSG_TYPE_TX_COMPL_IND, (u8)(card_sw.report & 7), 1, 0 }; put_unaligned_le16(le16_to_cpu(d->id), e + 4); card_n.reports++; htt_up(e, 8); break; }
	}
}
/* the engine for service S in direction DIR (1: to the driver, 2: from it) */
static u8 engine_of(u32 s, u32 dir)
{
	for (u32 a = SVC; a < SVC + 12 * 24; a += 12)
		if (get_unaligned_le32(dram + a) == s && get_unaligned_le32(dram + a + 4) == dir) return dram[a + 8] & 7;
	FAULT("no engine for service %x, direction %u", s, dir);
	return 0;
}
static void htc_down(int pipe, const u8 *p, u32 len)
{
	const struct ath10k_htc_hdr *h = (const void *)p; const u8 *b = p + sizeof *h; u32 l = le16_to_cpu(h->len);
	if (len < sizeof *h || l + sizeof *h > len) { FAULT("engine %d: a message of %u says %u", pipe, len, l); return; }
	if (h->eid == 0) {
		const struct ath10k_htc_msg *m = (const void *)b; struct ath10k_htc_msg r;
		memset(&r, 0, sizeof r);
		switch (le16_to_cpu(m->hdr.message_id)) {
		case ATH10K_HTC_MSG_CONNECT_SERVICE_ID: {
			u16 s = le16_to_cpu(m->connect_service.service_id);
			r.hdr.message_id = cpu_to_le16(ATH10K_HTC_MSG_CONNECT_SERVICE_RESP_ID); r.connect_service_response.service_id = m->connect_service.service_id;
			r.connect_service_response.max_msg_size = cpu_to_le16(2000);
			if (s == ATH10K_HTC_SVC_ID_WMI_CONTROL) { r.connect_service_response.eid = ep_wmi = 1; wmi_in = engine_of(s, 1); wmi_out = engine_of(s, 2); }
			else if (s == ATH10K_HTC_SVC_ID_HTT_DATA_MSG) { r.connect_service_response.eid = ep_htt = 2; htt_in = engine_of(s, 1); htt_out = engine_of(s, 2); }
			else r.connect_service_response.status = 1;
			htc_up(1, 0, &r, sizeof r); break; }
		case ATH10K_HTC_MSG_SETUP_COMPLETE_ID: case ATH10K_HTC_MSG_SETUP_COMPLETE_EX_ID: service_ready(); break;
		default: FAULT("HTC message %u", le16_to_cpu(m->hdr.message_id));
		}
	} else if (h->eid == ep_wmi && pipe == wmi_out) {
		int c = (int)DIV_ROUND_UP(len, 1792);
		if ((credits -= c) < 0) FAULT("more commands than credits");
		if (!card_sw.hung) { credits_back += c; wmi_down(b, l); }
	} else if (h->eid == ep_htt && pipe == htt_out) { if (!card_sw.stuck) htt_down(b, l); }
	else FAULT("engine %d: a message for %u", pipe, h->eid);
}

/* ---- the boot loader ---- */
static void bmi(const u8 *p, u32 len)
{
	u32 id = get_unaligned_le32(p), a = len >= 8 ? get_unaligned_le32(p + 4) : 0, n = len >= 12 ? get_unaligned_le32(p + 8) : 0; u8 r[256] = { 0 };
	if (up || booting) { FAULT("boot loader command %u after the start", id); return; }
	if (card_sw.no_bmi) return;
	bool mem = a >= 0x400000 && a < 0x500000 && a - 0x400000 + n <= sizeof dram;
	switch (id) {
	case BMI_DONE: {
		struct ath10k_htc_msg m;
		memset(&m, 0, sizeof m); m.hdr.message_id = cpu_to_le16(ATH10K_HTC_MSG_READY_ID); m.ready_ext.base.credit_count = cpu_to_le16(4); m.ready_ext.base.credit_size = cpu_to_le16(1792); m.ready_ext.base.max_endpoints = 8;
		booting = true; credits = 4; card_n.boots++; htc_up(1, 0, &m, sizeof m); up = true; break; }
	case BMI_READ_MEMORY: if (n > sizeof r) { FAULT("reads %u bytes at once", n); break; } if (mem) memcpy(r, dram + (a - 0x400000), n); give(1, r, n); break;
	case BMI_WRITE_MEMORY: if (n + 12 > len) FAULT("writes %u bytes with a message of %u", n, len); else if (mem) { memcpy(dram + (a - 0x400000), p + 12, n); if (a >= 0x400000 + BOARD && a < 0x400000 + BOARD + 0x4000) card_n.board_bytes += n; } break;
	case BMI_EXECUTE: put_unaligned_le32(0, r); give(1, r, 4); break;
	case BMI_SET_APP_START: case BMI_WRITE_SOC_REGISTER: break;
	case BMI_READ_SOC_REGISTER: give(1, r, 4); break;
	case BMI_GET_TARGET_INFO: put_unaligned_le32(12, r); put_unaligned_le32(card_type->version, r + 4); put_unaligned_le32(6, r + 8); give(1, r, 12); break;
	case BMI_LZ_STREAM_START: break;
	case BMI_LZ_DATA: if (a + 8 > len) FAULT("%u bytes of firmware in a message of %u", a, len); card_n.fw_bytes += a; break;
	default: FAULT("boot loader command %u", id);
	}
}

/* ---- the engines ---- */
static void engine(int n)
{
	static u8 b[8192];
	while (R(CE(n) + SRRI) != R(CE(n) + SW)) {
		u32 len = 0, at = R(CE(n) + SRRI), flags; struct ce_desc *d;
		if (n == 7) {					/* the driver's way into the card's memory: one buffer to another */
			u32 to = R(CE(7) + DRRI); struct ce_desc *e; u8 *f, *t; u32 l;
			if (to == R(CE(7) + DW)) return;
			if (!(d = ring(n, SR, SRN, at)) || !(e = ring(n, DR, DRN, to))) return;
			l = le16_to_cpu(d->nbytes);
			if (!(f = ce_mem(le32_to_cpu(d->addr), l, "window")) || !(t = ce_mem(le32_to_cpu(e->addr), l, "window"))) return;
			/* the firmware comes in pieces of 2 KB, most of it for 0x980000 and up. The driver passes on 20 bits of an address, so here that
			 * would lie over the tables at 0x40xxxx; how the chip keeps the two apart isn't known. They are counted and not kept */
			if (l >= 1024 && (t >= dram && t < dram + sizeof dram || t >= iram && t < iram + sizeof iram)) card_n.fw_bytes += l;
			else memmove(t, f, l); e->nbytes = d->nbytes;
			R(CE(7) + DRRI) = (to + 1) & (R(CE(7) + DRN) - 1); R(CE(7) + SRRI) = (at + 1) & (R(CE(7) + SRN) - 1);
			raise(7); continue;
		}
		do {						/* a message in pieces */
			u8 *f; u32 l;
			if (at == R(CE(n) + SW)) { FAULT("engine %d: a message without its end", n); return; }
			if (!(d = ring(n, SR, SRN, at))) { R(CE(n) + SRRI) = R(CE(n) + SW); return; }
			l = le16_to_cpu(d->nbytes); flags = le16_to_cpu(d->flags);
			if (len + l > sizeof b || !(f = ce_mem(le32_to_cpu(d->addr), l, "sending"))) { R(CE(n) + SRRI) = R(CE(n) + SW); return; }
			sentLook("descriptor", d, 8); if (up) sentLook("piece of a message", f, l);
			memcpy(b + len, f, l); len += l; at = (at + 1) & (R(CE(n) + SRN) - 1);
		} while (flags & 1);
		R(CE(n) + SRRI) = at; raise(n);
		if (up) SAY("engine %d takes %u bytes: %02x %02x %02x %02x | %08x", n, len, b[0], b[1], b[2], b[3], get_unaligned_le32(b + 8));
		if (n != 0 || up) sentKind("message", b, len, 8, 4);
		if (n == 0 && !up) bmi(b, len); else if (up) htc_down(n, b, len);
	}
}
/* what the card does by itself; under the lock */
void card_step(void)
{
	if (card_sw.gone) return;
	if (!up) return;
	for (int n = 0; n < 5; n++) if (R(CE(n) + SRN) && !(n == 4 && card_sw.lag)) engine(n);
	if (scan.on && !scan.wait--) {
		scan.wait = 3;
		if (scan.at == scan.n) { if (!card_sw.no_scan_end) { scan_says(WMI_SCAN_EVENT_COMPLETED, WMI_SCAN_REASON_COMPLETED, 0); scan.on = false; } else scan.wait = 1000; }
		else { scan_says(WMI_SCAN_EVENT_FOREIGN_CHANNEL, WMI_SCAN_REASON_COMPLETED, scan.freq[scan.at]); if (scan.freq[scan.at] == card_beacon_freq) card_beacon_now(card_beacon_freq); scan.at++; }
	}
	if (credits_back) htc_up(wmi_in, ep_wmi, NULL, 0);
	while (q_out != q_in) {
		struct up *u = &q[q_out % QUEUE];
		if (u->delay) { u->delay--; break; }
		if (!host_master) break;
		if (!give(u->pipe, u->d, u->len)) break;
		q_out++;
	}
}
int card_receive(const struct card_rx *r, int parts)
{
	struct { u8 type; struct htt_rx_in_ord_ind h; struct htt_rx_in_ord_msdu_desc d[32]; } __packed e = { HTT_TLV_T2H_MSG_TYPE_RX_IN_ORD_PADDR_IND };
	const __le32 *idx, *base; u32 have;
	if (!up || !rx.on || !host_master || q_in - q_out > QUEUE / 2) return -1;
	if (!(idx = host_dma(rx.shadow, 4)) || !(base = host_dma(rx.base, rx.len * 4))) { FAULT("the receive ring is no memory of the driver"); return -1; }
	have = (le32_to_cpu(*idx) - rx.rd) & (rx.len - 1);
	if (have > card_n.rx_buffers) card_n.rx_buffers = have;
	if (have < (u32)parts || parts > 32) return -1;
	for (int i = 0; i < parts; i++, r++) {
		u32 a = le32_to_cpu(base[rx.rd]), n = r->raw ? r->hlen + r->len + 12 : 24 + r->len, enc = r->clear ? HTT_RX_MPDU_ENCRYPT_NONE : HTT_RX_MPDU_ENCRYPT_AES_CCM_WPA2;
		struct htt_rx_desc_v1 *d = host_dma(a, rx.bufsize); u8 *p; u32 hl = r->hlen - (r->clear ? 0 : 8);
		if (!d) { FAULT("receive buffer %x is no memory of the driver", a); return -1; }
		memset(d, 0, sizeof *d); p = d->msdu_payload;
		d->attention.flags = cpu_to_le32((r->undone ? 0 : 1u << 31) | 3 | (r->fcs_err ? 1u << 30 : 0) | (r->decrypt_err ? 1u << 29 : 0) | (r->no_peer ? 8 : 0));
		d->mpdu_start.info0 = cpu_to_le32(enc << 28);
		d->msdu_start.common.info1 = cpu_to_le32((r->raw ? 0u : 1u) << 8);
		d->msdu_end.common.info0 = cpu_to_le32((r->first ? 1u << 14 : 0) | (r->last ? 1u << 15 : 0));
		d->ppdu_start.info0 = 4;			/* 11a/g rates */
		d->ppdu_start.info1 = cpu_to_le32(0xb);
		memcpy(d->rx_hdr_status, r->hdr, hl); if (!r->clear && !r->no_pn) memcpy(d->rx_hdr_status + ALIGN(hl, 4), r->hdr + hl, 8);
		if (!r->raw && !(r->first && r->last)) { u8 *q = d->rx_hdr_status + ALIGN(hl, 4) + (r->clear ? 0 : 8); memcpy(q, r->da, 6); memcpy(q + 6, r->sa, 6); q[12] = (u8)(r->len >> 8); q[13] = (u8)r->len; }
		if (r->raw) { memcpy(p, r->hdr, r->hlen); memcpy(p + r->hlen, r->body, r->len); memset(p + r->hlen + r->len, 0xee, 12); }
		else { memcpy(p, r->hdr, 24); p[0] = 0x08; memcpy(p + 4, r->da, 6); memcpy(p + 16, r->sa, 6); memcpy(p + 24, r->body, r->len); }
		if (offsetof(struct htt_rx_desc_v1, msdu_payload) + n > rx.bufsize) FAULT("a frame larger than its buffer");
		if (r->llc) memcpy(d->rx_hdr_status + ALIGN(hl, 4), r->body, 8);
		if (r->offload) {				/* no descriptor: the short header, then the frame as it is */
			struct htt_rx_offload_msdu *o = (void *)d; memset(d, 0, sizeof *d); n = 24 + r->len; o->msdu_len = cpu_to_le16(r->says ? r->says - 1 : n);
			memcpy(o->payload, r->hdr, 24); memcpy(o->payload + 24, r->body, r->len); e.h.info |= HTT_RX_IN_ORD_IND_INFO_OFFLOAD_MASK;
		}
		e.d[i].msdu_paddr = cpu_to_le32(r->stray ? a + 0x20000000 : a); e.d[i].msdu_len = cpu_to_le16(r->says ? r->says - 1 : n);
		rx.rd = (rx.rd + 1) & (rx.len - 1);
	}
	for (u32 i = 1; i < 16; i++) if (peer[i].used) e.h.peer_id = cpu_to_le16(i);
	e.h.msdu_count = cpu_to_le16(parts);
	htt_up(&e, (u32)(1 + sizeof(struct htt_rx_in_ord_ind) + (u32)parts * 8));
	return 0;
}
int card_left(void) { return (int)(q_in - q_out); }
/* every ring the card knows must be memory of the driver at the moment the bus is given or taken */
void card_rings(const char *when)
{
	bool any = false; static u32 taken;		/* TAKEN: resets there had been when the bus was taken last */
	for (int n = 0; n < 8; n++) any |= R(CE(n) + SR) || R(CE(n) + DR);
	if (!any && !strcmp(when, "on")) FAULT("the bus is given before the card has a ring");
	if (strcmp(when, "on")) taken = card_n.resets;
	else if (card_n.resets == taken) FAULT("the bus is given to a card nobody has reset since it lost it");
	for (int n = 0; n < 8; n++) {
		if (R(CE(n) + SR) && !host_dma(R(CE(n) + SR), 8 * R(CE(n) + SRN))) FAULT("bus %s: engine %d sends from memory that isn't the driver's", when, n);
		if (R(CE(n) + DR) && !host_dma(R(CE(n) + DR), 8 * R(CE(n) + DRN))) FAULT("bus %s: engine %d receives into memory that isn't the driver's", when, n);
	}
	if (rx.on && !host_dma(rx.base, rx.len * 4)) FAULT("bus %s: the receive ring isn't the driver's", when);
}

/* ---- the machine's side ---- */
u32 host_mmio_read(const volatile void *p, int size);
void host_mmio_write(volatile void *p, int size, u32 v);
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 a = (u32)((const volatile char *)p - host_bar);
	if (!host_locked()) FAULT("read of %x without the lock", a);
	if (size != 4 || a % 4 || a >= sizeof regs) { FAULT("read of %d bytes at %x", size, a); return ~0u; }
	card_sw.nread++;
	if (card_sw.dies_at && card_sw.nread >= card_sw.dies_at) card_sw.gone = true;
	if (card_sw.gone) return ~0u;
	if (a == RTC_STATE) return R(SOC_WAKE) & 1 ? 3 : 0;
	if (a < 0x80000 && !(R(SOC_WAKE) & 1)) { FAULT("read of %x from a sleeping card", a); return 0xdeadbeef; }
	switch (a) {
	case FW_IND: if (init_reads && !--init_reads) R(FW_IND) |= 2; break;
	case CE_SUM: return summary();
	case CE(0) + SRRI: case CE(3) + SRRI: case CE(4) + SRRI: return card_sw.ahead ? R(a - SRRI + SW) + card_sw.ahead : R(a);
	case IRQ_CAUSE: return R(IRQ_CAUSE) | summary() << 3;
	case CHIP_ID: return card_type->chip_id;
	}
	return R(a);
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 a = (u32)((volatile char *)p - host_bar), old;
	if (!host_locked()) FAULT("write of %x without the lock", a);
	if (size != 4 || a % 4 || a >= sizeof regs) { FAULT("write of %d bytes at %x", size, a); return; }
	if (card_sw.gone) return;
	if (a < 0x80000 && !(R(SOC_WAKE) & 1)) { FAULT("write of %x to a sleeping card", a); return; }
	old = R(a);
	if (a >= CE(0) && a < CE(8)) {
		u32 n = (a - CE(0)) / 0x400, o = (a - CE(0)) % 0x400;
		if (o == IS) { R(a) &= ~v; return; }
		if (o == 0x18) v = (v & ~8u) | (v & 1) << 3;	/* halted as soon as told */
		R(a) = v;
		if (o == IE && (v & 1) && (R(CE(n) + IS) & 1)) msi = true;
		if (o == SW && R(CE(n) + SRN) && (n == 7 || (n == 0 && !up))) engine((int)n);	/* the driver waits for these without sleeping */
		if (o == DW && n == 7) engine(7);
		return;
	}
	R(a) = v;
	switch (a) {
	case GLOBAL_RESET: if (v & 1 && !(old & 1)) cpu_reset(); break;
	case SOC_RESET: if (v & 0x40) { cpu_reset(); R(SOC_RESET) &= ~0x40u; if (card_sw.long_reset) rtw_os_delay_us(60000); }	/* (goes back by itself) */
		 if (v & 1 && !(old & 1)) for (int i = 0; i < 8; i++) memset(&R(CE(i)), 0, 0x400); break;
	case FW_IND: if (!(v & 1)) R(IRQ_CAUSE) &= ~0x400u; break;
	case IRQ_CLEAR: R(IRQ_CLEAR) = 0; break;
	}
}
int card_unset(void) { return sentEnd("ath10k unset", 20); }
