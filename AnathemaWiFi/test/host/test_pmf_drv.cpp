/*
 * Protected management frames in the Intel driver (host test, the driver's own source on kit.h): a made-up access point
 * with the real 4-way handshake, and somebody else who writes frames in its name. Everything goes in as the card
 * delivers it and is looked at as the card would send it.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <functional>
#include <string>
#include <vector>
#include "../../src/iwl/IwlBackend.cpp"
#include "../../src/crypto/crypto.h"
#include "../../src/crypto/cmac.h"
#include "fake_card.h"
#include "wait_limit.h"  /* WaitLimit additions under MIT */

static int bad;
static const char *card;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL %s: ", card); printf(__VA_ARGS__); putchar('\n'); } } while (0)

static const uint8_t kAp[6] = { 0x0a, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa }, kUs[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t kAll[6] = { 255, 255, 255, 255, 255, 255 };
typedef std::string Bytes;
static Bytes B(std::initializer_list<int> l) { Bytes s; for (int i : l) s += (char)i; return s; }
enum Net { kPlain, kOptional, kRequired };
/* the cards of fake_card.h and one of the 7000 family: frames in two parts, older commands, off without its boot argument */
static const FakeCard k7260 = { "7260", 0x08b1, 0x144, 0 };
static std::vector<FakeCard> cardList(const char *only)
{
	std::vector<FakeCard> l;
	for (auto &c : kCards) if (!only || !strcmp(only, c.name)) l.push_back(c);
	if (!only || !strcmp(only, k7260.name)) l.push_back(k7260);
	return l;
}
enum { kGood = 3 | IWL_RX_MPDU_STATUS_MIC_OK | IWL_RX_MPDU_STATUS_DECRYPTED };
struct Sent { uint8_t sub; bool marked, sealed; Bytes body; uint64_t at; };     /* marked: the header's bit; sealed: the card encrypts */
struct Cmd { uint16_t id; Bytes b; };

struct Ap {
	static Ap *it;
	static const char *swName;                      /* the boot argument that SW is the value of, -1: not given */
	FakeClient cl;
	IOPCIDevice *pci;
	IwlBackend *b;
	const bool old, gen1;                           /* old: the 7000 family */
	Net net;
	std::vector<Sent> sent;
	std::vector<Cmd> cmds;
	Bytes all;                                      /* every command and frame, in order */
	std::vector<std::pair<uint64_t, std::function<void()>>> later;
	uint8_t pmk[32], ptk[48], igtk[2][16];
	uint64_t pn = 0, ipn[2] = { 6, 0 };             /* the numbers of the frames we protect */
	uint8_t replay = 0;
	unsigned kid = 0, refuse = 0, refuseSt = 30;    /* refuse: so many associations */
	Bytes refuseIes;
	uint32_t from = 0;
	bool busy = false, answers = true, up = false, refuseIgtk = false, mute = false;     /* mute: no word about keys */
	int akm = 2;                                    /* 8: WPA3 (test_sae_drv.cpp), with this RSN extension element */
	bool both = false;                              /* ... and WPA2 beside it: the kind of join decides which it is */
	Bytes xe, xe3;
	std::function<bool(uint8_t, const uint8_t *, uint32_t)> first;          /* hears a frame before the access point; true: it was for him */

	Ap(const FakeCard &c, Net n, int sw) : old(c.device == k7260.device), gen1(old || c.device == 0x2526), net(n)
	{
		kitBootArg = sw >= 0 ? swName : nullptr; kitBootVal = (uint32_t)sw;
		kitBootArgs = old ? "anxwifi_7000=1" : "";
		srand(1);
		pci = fakePci(c);
		it = this;
		b = (IwlBackend *)anxwifi_intel_create((IOService *)pci, (OSObject *)pci, &cl);
		KIT_CHECK(b, "no backend: %s", kitLastLog);
		memcpy(b->mac, kUs, 6);
		b->up = true;
		b->transInit();
		if (gen1) ((IwlGen1Backend *)b)->dataQueueOn = true;
		if (!old) b->fw.capa[68 / 32] |= 1u << 68 % 32; /* as every newer firmware we load */
		memset(pmk, 0x11, 32); memset(igtk[0], 0x41, 16); memset(igtk[1], 0x51, 16);
		kitOnSleep = [] { it->tick(); };
	}
	~Ap() { kitOnSleep = nullptr; b->ctlThread = nullptr; delete b; pci->release(); kitBootArg = nullptr; }

	/* ---- what the card delivers ---- */
	void rxOld(const Bytes &f, uint32_t status)
	{       /* the radio's part, then the frame with the status word behind it */
		uint8_t phy[4 + ANX_RX_PHY_LEN] = {}; phy[0] = REPLY_RX_PHY_CMD; phy[3] = 0x80;
		phy[4 + 22] = 6; phy[4 + 28] = phy[4 + 29] = 50;
		uint32_t n = 4 + 4 + (uint32_t)f.size() + 4;
		std::vector<uint8_t> p(n);
		p[0] = REPLY_RX_MPDU_CMD; p[3] = 0x80; p[4] = (uint8_t)f.size(); p[5] = (uint8_t)(f.size() >> 8);
		memcpy(&p[8], f.data(), f.size());
		if (status & IWL_RX_MPDU_STATUS_DECRYPTED) status |= ANX_RXL_SEC_CCM;
		memcpy(&p[8 + f.size()], &status, 4);
		b->wl->closeGate(); b->handlePacket(phy, 4 + ANX_RX_PHY_LEN); b->handlePacket(p.data(), n); b->wl->openGate();
	}
	void rx(const Bytes &f, uint32_t status = 3)
	{
		if (old) return rxOld(f, status);
		uint32_t d = b->gen3 ? IWL_RX_DESC_SIZE_V3 : IWL_RX_DESC_SIZE_V1, n = 4 + d + (uint32_t)f.size();
		uint8_t *p = (uint8_t *)calloc(1, n);
		p[0] = REPLY_RX_MPDU_CMD; p[3] = 0x80;
		p[4 + RX_MPDU_LEN_OFF] = (uint8_t)f.size(); p[5 + RX_MPDU_LEN_OFF] = (uint8_t)(f.size() >> 8);
		memcpy(p + 4 + RX_MPDU_STATUS_OFF, &status, 4);
		memcpy(p + 4 + d, f.data(), f.size());
		b->wl->closeGate(); b->handlePacket(p, n); b->wl->openGate();
		free(p);
	}
	static Bytes frame(uint8_t sub, const Bytes &body, const uint8_t *to = kUs, uint8_t fl = 0)
	{ return B({ sub, fl, 0, 0 }) + Bytes((const char *)to, 6) + Bytes((const char *)kAp, 6) + Bytes((const char *)kAp, 6) + B({ 0, 0 }) + body; }
	Bytes sealed(uint8_t sub, const Bytes &body, uint64_t n)
	{ return frame(sub, B({ (int)n, (int)(n >> 8), 0, 0x20, 0, 0, 0, 0 }) + body, kUs, 0x40); }
	void ours(uint8_t sub, const Bytes &body) { rx(sealed(sub, body, ++pn), kGood); }        /* genuine: under the pairwise key */
	void clear(uint8_t sub, const Bytes &body, const uint8_t *to = kUs) { rx(frame(sub, body, to)); }
	Bytes signedGroup(uint8_t sub, const Bytes &body, unsigned id, uint64_t n)
	{
		Bytes f = frame(sub, body, kAll) + B({ 76, 16, (int)id, 0, (int)n, (int)(n >> 8), 0, 0, 0, 0 }) + Bytes(8, 0);
		anx_bip_mic(igtk[id - 4], (const uint8_t *)f.data(), f.size(), (uint8_t *)&f[f.size() - 8]);
		return f;
	}

	/* ---- the access point ---- */
	Bytes rsn()
	{
		Bytes r = B({ 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4 }) + (both ? B({ 2, 0, 0, 0x0f, 0xac, 2, 0, 0x0f, 0xac, 8 }) : B({ 1, 0, 0, 0x0f, 0xac, akm })) + B({ net == kRequired ? 0xc0 : net ? 0x80 : 0, 0 });
		if (net) r += B({ 0, 0, 0, 0x0f, 0xac, 6 });
		return B({ 48, (int)r.size() }) + r;
	}
	static Bytes kde(int type, const Bytes &d) { return B({ 0xdd, (int)d.size() + 4, 0, 0x0f, 0xac, type }) + d; }
	void eapol(uint16_t info, bool nonce, Bytes kd)
	{
		if (mute) return;
		uint8_t p[512] = { 2, 3 }, d[20];
		size_t n = 0;
		if (!kd.empty()) {
			if (kd.size() % 8) kd += (char)0xdd;
			kd.resize((kd.size() + 7) & ~(size_t)7);
			aes_key_wrap_ctx c; aes_key_wrap_set_key(&c, ptk + 16, 16);
			aes_key_wrap(&c, (const uint8_t *)kd.data(), kd.size() / 8, p + 99);
			n = kd.size() + 8;
		}
		if (akm == 8) info &= ~7;
		p[3] = (uint8_t)(95 + n); p[4] = 2; p[5] = (uint8_t)(info >> 8); p[6] = (uint8_t)info; p[8] = 16; p[16] = ++replay;
		if (nonce) memset(p + 17, 0x33 + kid, 32);
		p[98] = (uint8_t)n;
		if ((info & 0x100) && akm == 8) {
			AES_CMAC_CTX h; AES_CMAC_Init(&h); AES_CMAC_SetKey(&h, ptk); AES_CMAC_Update(&h, p, (unsigned)(99 + n)); AES_CMAC_Final(p + 81, &h);
		} else if (info & 0x100) {
			HMAC_SHA1_CTX h; HMAC_SHA1_Init(&h, ptk, 16); HMAC_SHA1_Update(&h, p, (unsigned)(99 + n)); HMAC_SHA1_Final(d, &h);
			memcpy(p + 81, d, 16);
		}
		Bytes f = frame(0x08, B({ 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e }) + Bytes((char *)p, 99 + n), kUs, 0x02);
		static uint8_t seq; f[22] = (char)(++seq << 4);
		rx(f);
	}
#ifdef PLAIN_ONLY                                       /* (an older driver has no pmf) */
	Bytes groupKeys() { return kde(1, B({ 1 + (int)kid, 0 }) + Bytes(16, (char)(0x61 + kid))); }
#else
	Bytes groupKeys() { return kde(1, B({ 1 + (int)kid, 0 }) + Bytes(16, (char)(0x61 + kid))) + (net && b->pmf.on ?
	    kde(9, B({ 4 + (int)kid, 0, (int)ipn[kid], 0, 0, 0, 0, 0 }) + Bytes((char *)igtk[kid], 16)) : Bytes()); }
#endif
	void rekeyGroup() { kid ^= 1; eapol(0x1382, false, groupKeys()); }
	void rekeyPair() { up = false; eapol(0x008a, true, {}); }
	void heard(uint8_t sub, bool marked, bool enc, const uint8_t *q, uint32_t n)
	{
		if ((sub & 0x0c) == 0) sent.push_back({ sub, marked, enc, Bytes((const char *)q, n), nowMs() });
		if (first && first(sub, q, n)) return;
		if (sub == 0xb0) clear(0xb0, B({ 0, 0, 2, 0, 0, 0 }));
		else if (sub == 0x00) {
			if (refuse) { refuse--; clear(0x10, B({ 0x11, 0, (int)refuseSt, 0, 0, 0 }) + refuseIes); return; }
			clear(0x10, B({ 0x11, 0, 0, 0, 5, 0xc0 }));
			pn = 0; eapol(0x008a, true, {});
		} else if (sub == 0xd0 && answers && n >= 4 && q[0] == 8 && q[1] == 0 && marked && enc) {
			ours(0xd0, B({ 8, 1, q[2], q[3] }));
		} else if ((sub & 0x0c) == 8 && n > 8 + 99 && q[6] == 0x88 && !up && q[8 + 98]) {      /* message 2: it has data */
			uint8_t an[32], ctx[76];
			memset(an, 0x33 + kid, 32);
			const uint8_t *sn = q + 8 + 17;
			memcpy(ctx, kUs, 6); memcpy(ctx + 6, kAp, 6);                          /* ours is the smaller */
			bool less = memcmp(sn, an, 32) < 0;
			memcpy(ctx + 12, less ? sn : an, 32); memcpy(ctx + 44, less ? an : sn, 32);
			if (akm == 8) anx_kdf_sha256(pmk, 32, "Pairwise key expansion", ctx, 76, ptk, 48);
			else anx_wpa_prf(pmk, 32, (const uint8_t *)"Pairwise key expansion", 23 /* with its 0 */, ctx, 76, ptk, 48);
			up = true;
			eapol(0x13ca, true, rsn() + xe3 + groupKeys());
		}
	}

	/* ---- the card ---- */
	void command()
	{
		const uint8_t *c = b->cmdBuf.va + (size_t)((b->cmdWrite - 1) & ((gen1 ? (uint32_t)kCmdQueueSize : (uint32_t)b->cmdQueueSize) - 1)) * kCmdBufSize;
		uint16_t id = c[1] == LONG_GROUP ? c[0] : WIDE_ID(c[1], c[0]);
		uint16_t len; memcpy(&len, c + 4, 2);
		Bytes body((const char *)c + sizeof(iwl_cmd_header_wide), len);
		cmds.push_back({ id, body });
		all += B({ 'C', c[1], c[0] });
		if (id != WIDE_ID(DATA_PATH_GROUP, SCD_QUEUE_CONFIG_CMD)) all += body;                 /* (addresses of memory in it) */
		uint8_t a[24] = { c[0], c[1], c[2], c[3] };
		uint32_t n = 8;
		if (id == ADD_STA || id == ADD_STA_KEY || id == SCAN_OFFLOAD_ABORT_CMD) a[4] = 1;
		if (id == WIDE_ID(DATA_PATH_GROUP, SCD_QUEUE_CONFIG_CMD)) { a[4] = 1; a[6] = 1; n = 12; from = 0; }
		if (id == TIME_EVENT_CMD) n = 4 + sizeof(iwl_time_event_resp);
		if (id == TXPATH_FLUSH) b->dataRead = b->dataWrite & (kDataQueueSize - 1);
		if (refuseIgtk && igtkCmd(cmds.back())) a[4] = 7;
		b->wl->closeGate(); b->handlePacket(a, n); b->wl->openGate();
		if (id == WIDE_ID(MAC_CONF_GROUP, SESSION_PROTECTION_CMD) || id == TIME_EVENT_CMD) b->post(EV_SESSION_START);
		if (id == SCAN_ABORT_UMAC || id == SCAN_OFFLOAD_ABORT_CMD) b->post(EV_SCAN_DONE);
	}
	void frames()
	{
		if (b->dataQueue < 0) { from = b->dataWrite; return; }
		const uint32_t mask = (gen1 ? (uint32_t)IwlGen1Backend::kQueueSize : (uint32_t)kDataQueueSize) - 1;
		if (from == b->dataWrite) return;
		for (; from != b->dataWrite; from++) {
			const uint8_t *c = b->dataBuf.va + (size_t)(from & mask) * kTxBufSize + 4, *f;
			bool enc;
			if (gen1) { f = c + sizeof(iwl_tx_cmd_v6); enc = (((const iwl_tx_cmd_v6 *)c)->sec_ctl & 7) == TX_CMD_SEC_CCM; }
			else if (b->gen3) { f = c + sizeof(iwl_tx_cmd_gen3); enc = !(((const iwl_tx_cmd_gen3 *)c)->flags & IWL_TX_FLAGS_ENCRYPT_DIS); }
			else { f = c + sizeof(iwl_tx_cmd_gen2); enc = !(((const iwl_tx_cmd_gen2 *)c)->flags & IWL_TX_FLAGS_ENCRYPT_DIS); }
			uint32_t len = gen1 ? ((const iwl_tx_cmd_v6 *)c)->len : b->gen3 ? ((const iwl_tx_cmd_gen3 *)c)->len : ((const iwl_tx_cmd_gen2 *)c)->len;
			uint32_t h = 24 + (gen1 && enc ? 8 : 0);
			all += 'F'; all += (char)enc; all += Bytes((const char *)f, len);
			if ((f[0] & 0xfc) == 0x48) continue;                                    /* empty */
			heard(f[0], f[1] & 0x40, enc, f + h, len - h);
		}
		uint8_t r[64] = {};
		uint32_t so = gen1 ? TX_RESP_V3_SSN_OFF : TX_RESP_SSN_OFF, at = from & mask;
		memcpy(r + so, &at, 4);
		b->wl->closeGate(); b->handleTxResp(r, so + 4); b->wl->openGate();
	}
	void tick()
	{
		if (busy) return;
		busy = true;
		for (size_t i = 0; i < later.size(); i++)
			if (later[i].first && nowMs() >= later[i].first) { later[i].first = 0; auto f = later[i].second; f(); }
		if (b->cmdWaiting && !b->fwDead) command();
		else frames();
		busy = false;
	}
	void in(unsigned ms, std::function<void()> f) { later.push_back({ nowMs() + ms, f }); }
	/* the driver's own thread works for MS */
	void run(unsigned ms)
	{
		in(ms, [this] { b->quitting = true; });
		b->lastBeaconMs = nowMs();
		b->ctlLoop();
		b->quitting = false;
	}

	int join(uint32_t flags = 0, const char *pass = nullptr)
	{
		Bss &s = b->bss[0];
		memset(&s, 0, sizeof s);
		s.valid = true;
		memcpy(s.r.bssid, kAp, 6);
		memcpy(s.r.ssid, "net", 3); s.r.ssidLen = 3;
		s.r.channel = 6; s.r.rssi = -50; s.r.security = kWiFiSecWPA2PSK; s.r.beaconInterval = 100; s.r.capability = 0x11;
		Bytes r = rsn() + xe;
		memcpy(s.ies, r.data(), r.size()); s.r.iesLen = (uint16_t)r.size();
		s.seenAt = nowMs();
		WiFiJoinParams p;
		memset(&p, 0, sizeof p);
		memcpy(p.ssid, "net", 3); p.ssidLen = 3; p.security = kWiFiSecWPA2PSK; p.flags = flags; p.hasPMK = true;
		memcpy(p.pmk, pmk, 32);
		if (pass) { p.hasPMK = false; p.security = akm == 8 || both ? kWiFiSecWPA3SAE : kWiFiSecWPA2PSK; strlcpy(p.passphrase, pass, sizeof p.passphrase); }
		up = false; replay = 0; kid = 0;
		return b->doJoin(p);
	}
	bool joined() { return b->linkState == kLinkUp; }
	static bool igtkCmd(const Cmd &c) { return c.id == MGMT_MCAST_KEY || (c.id == WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD) && ((const iwl_sec_key_cmd *)c.b.data())->u.add.key_id >= 4); }
	unsigned count(uint8_t sub) { unsigned n = 0; for (auto &s : sent) n += s.sub == sub; return n; }
	const Sent *last(uint8_t sub) { for (size_t i = sent.size(); i--;) if (sent[i].sub == sub) return &sent[i]; return nullptr; }
};
Ap *Ap::it;
const char *Ap::swName = "anxwifi_pmf";

static const Bytes kReason7 = B({ 7, 0 }), kReason4 = B({ 4, 0 }), kSwitch = B({ 0, 4, 37, 3, 1, 11, 5 });      /* go to channel 11 */

/* a network without protection: what goes to the card and into the air, byte for byte */
static Bytes plain(const FakeCard &c, Net n, int sw)
{
	Ap a(c, n, sw);
	int r = a.join();
	T(r == kWiFiOK && a.joined(), "a plain WPA2 join: %d, last line: %s", r, kitLastLog);
	a.run(300);
	a.rekeyGroup(); a.run(300);
	a.clear(0xd0, B({ 8, 0, 1, 2 }));               /* a question we never agreed to answer */
	a.clear(0xc0, kReason7, kAll);
	a.run(300);
	T(a.joined() && !a.count(0xd0) && !a.count(0xc0), "a plain network: something changed by frames that say nothing here");
	a.b->doDisconnect(3, true);
	T(a.count(0xc0) == 1 && !a.last(0xc0)->marked && !a.last(0xc0)->sealed, "leaving a plain network");
	T(a.join() == kWiFiOK, "the second plain join");
	a.clear(0xc0, kReason7);
	a.run(100);
	T(!a.joined() && a.cl.reason == 7, "a plain network's deauthentication is obeyed");
	return a.all;
}
#ifndef PLAIN_ONLY

static void joins(const FakeCard &c)
{
	{
		Ap a(c, kRequired, 0);
		T(a.join() == kWiFiErrUnsupported && a.sent.empty() && a.cmds.empty(), "a network that requires protection is joined with anxwifi_pmf=0");
		WiFiCapabilities q; a.b->getCapabilities(&q);
		T(!(q.flags & kCapProtectedMgmt), "announced with anxwifi_pmf=0");
	}
	{       /* by itself: protection where the network insists, and nowhere else */
		Ap a(c, kRequired, -1);
		WiFiCapabilities q; a.b->getCapabilities(&q);
		T((q.flags & kCapProtectedMgmt) && (q.securities & kWiFiSecWPA3SAE), "not announced by itself");
		T(a.join() == kWiFiOK && a.joined() && a.b->pmfOn(), "a network that requires protection: %s", kitLastLog);
	}
	{
		Ap a(c, kOptional, -1);
		T(a.join() == kWiFiOK && a.joined() && !a.b->pmf.on, "protection that is only offered is taken without the switch");
	}
	{
		Ap a(c, kRequired, 1);
		WiFiCapabilities q; a.b->getCapabilities(&q);
		T(q.flags & kCapProtectedMgmt, "not announced with the switch");
		T(a.join(kJoinExternalSupplicant) == kWiFiErrUnsupported, "macOS's own supplicant on a network that requires protection");
		int r = a.join();
		T(r == kWiFiOK && a.joined(), "join with protection: %d, last line: %s", r, kitLastLog);
		const Sent *s = a.last(0x00);
		T(s && s->body.find(B({ 0, 0x0f, 0xac, 2, 0x80, 0, 0, 0, 0, 0x0f, 0xac, 6 })) != Bytes::npos, "the association request does not promise protection");
		unsigned pair = 0, igtk = 0;
		for (auto &k : a.cmds) {
			const iwl_sec_key_cmd *n = (const iwl_sec_key_cmd *)k.b.data();
			const iwl_mvm_mgmt_mcast_key_cmd *o = (const iwl_mvm_mgmt_mcast_key_cmd *)k.b.data();
			const iwl_mvm_mgmt_mcast_key_cmd_v1 *old = (const iwl_mvm_mgmt_mcast_key_cmd_v1 *)k.b.data();
			if (k.id == MGMT_MCAST_KEY && a.old) igtk += k.b.size() == 68 && old->key_id == 4 && !memcmp(old->igtk, a.igtk[0], 16) && old->receive_seq_cnt == 6 &&
			    old->ctrl_flags == STA_KEY_FLG_CCM && old->sta_id == kStaId && Bytes((const char *)old->k1, 32) == Bytes(32, 0);
			else if (k.id == MGMT_MCAST_KEY) igtk += k.b.size() == 52 && o->key_id == 4 && !memcmp(o->igtk, a.igtk[0], 16) && o->receive_seq_cnt == 6 && o->ctrl_flags == STA_KEY_FLG_CCM;
			else if (Ap::igtkCmd(k)) igtk += n->u.add.key_id == 4 && !memcmp(n->u.add.key, a.igtk[0], 16) && n->u.add.key_flags == 0x62 && n->u.add.rx_seq == 6;
			else if (k.id == WIDE_ID(DATA_PATH_GROUP, SEC_KEY_CMD)) pair += n->u.add.key_id == 0 && n->u.add.key_flags == 0x22;
			else if (k.id == ADD_STA_KEY) { uint16_t f; memcpy(&f, k.b.data() + __builtin_offsetof(iwl_mvm_add_sta_key_cmd_v1, key_flags), 2); pair += (f & STA_KEY_MFP) && !(f & STA_KEY_MULTICAST); }
		}
		T(pair == 1 && igtk == 1, "keys for the firmware: %u pairwise with the mark, %u for management frames", pair, igtk);
	}
	{       /* the firmware wants nothing to do with that key: the check is ours all the same */
		Ap a(c, kOptional, 1);
		a.refuseIgtk = true;
		T(a.join() == kWiFiOK && a.joined(), "a refused management key ends the join");
		Bytes f = a.signedGroup(0xc0, kReason4, 4, 7);
		f[24] ^= 1; a.rx(f); a.run(50);
		T(a.joined(), "a changed group deauthentication is believed when the firmware has no key");
		f[24] ^= 1; a.rx(f); a.run(50);
		T(!a.joined(), "the genuine one is not");
	}
}

/* silence of the access point ends the link after 8 s; a machine that stood still heard nothing either and has to listen first */
static void silence(const FakeCard &c)
{
	Ap a(c, kPlain, -1);
	const Bytes beacon = Ap::frame(0x80, Bytes(8, 0) + B({ 100, 0, 0x11, 0, 0, 3, 'n', 'e', 't' }), kAll);
	auto beacons = [&](unsigned from, unsigned to) { for (unsigned t = from; t < to; t += 100) a.in(t, [&] { a.rx(beacon); }); };
	auto stall = [&](unsigned at, unsigned ms) { a.in(at, [ms] { kitNs += ms * 1000000ull; }); };
	T(a.join() == kWiFiOK, "join");
	beacons(0, 5000); a.run(12000); T(a.joined(), "lost after 7 s of silence");
	a.run(9500); T(!a.joined(), "8 s of silence and still up");
	for (unsigned ms : { 9000u, 60000u }) {
		T(a.join() == kWiFiOK, "join");
		beacons(0, 500); stall(500, ms); beacons(ms + 1700, ms + 3000);     /* the first one a moment after the driver looks */
		a.in(ms + 3000, [&] { T(a.joined(), "the machine stood still for %u ms and the link is lost: %s", ms, kitLastLog); });
		a.run(ms + 12500); T(!a.joined(), "silence after the stand is not noticed");
		T(a.join() == kWiFiOK, "join");
		stall(500, ms); a.run(ms + 10500); T(!a.joined(), "the access point was gone after a stand of %u ms, not noticed", ms);
	}
	T(a.join() == kWiFiOK, "join");
	for (unsigned t = 500; t < 40000; t += 4000) stall(t, 2500);        /* again and again: it still ends */
	a.run(40000); T(!a.joined(), "a machine that stands still often never notices");
}

static void forged(const FakeCard &c)
{
	Ap a(c, kRequired, 1);
	T(a.join() == kWiFiOK, "join");
	int logs = kitLogs;
	a.clear(0xc0, kReason7);
	a.run(3000);
	T(a.joined(), "one forged deauthentication ends the link");
	T(a.count(0xd0) == 1 && a.last(0xd0)->marked && a.last(0xd0)->sealed && a.last(0xd0)->body.size() == 4, "%u questions to the access point (protected?)", a.count(0xd0));
	T(!a.b->pmf.query, "the answer did not end the question");
	T(kitLogs - logs < 12, "%d lines for one frame", kitLogs - logs);
	logs = kitLogs;
	const uint64_t start = nowMs();
	for (int i = 0; i < 60; i++) {                  /* a long time of them */
		for (int k = 0; k < 100; k++) a.clear(k & 1 ? 0xc0 : 0xa0, kReason7);
		a.run(500);
	}
	T(a.joined(), "6000 forged ones end the link");
	T(a.count(0xd0) >= 3 && a.count(0xd0) <= 2 + (nowMs() - start) / 10000, "%u questions in %llu s", a.count(0xd0), (unsigned long long)(nowMs() - start) / 1000);
	T(kitLogs - logs < 60, "%d lines for 6000 frames", kitLogs - logs);
	unsigned asked = a.count(0xd0);
	a.clear(0xd0, kSwitch); a.clear(0xd0, kSwitch, kAll);
	T(!a.b->csaAt, "a forged channel switch is believed");
	a.clear(0xc0, kReason7, kAll);
	Bytes f = a.signedGroup(0xc0, kReason7, 4, 9), g = f;
	for (size_t i : { (size_t)24, f.size() - 1, f.size() - 8, f.size() - 14, (size_t)16 }) { g = f; g[i] ^= 1; a.rx(g); }
	a.rx(a.signedGroup(0xc0, kReason7, 4, 6));      /* an old number */
	a.rx(a.signedGroup(0xc0, kReason7, 5, 60));     /* a key nobody handed out */
	a.clear(0xd0, B({ 8, 0, 1, 2 }));               /* asks in clear */
	/* under the pairwise key, but ... */
	a.pn = 40;
	a.rx(a.sealed(0xc0, kReason7, 41), kGood & ~IWL_RX_MPDU_STATUS_MIC_OK);
	a.rx(a.sealed(0xc0, kReason7, 41), kGood & ~IWL_RX_MPDU_STATUS_DECRYPTED);
	a.rx(a.sealed(0xc0, kReason7, 1), kGood);
	for (auto e : { std::pair<int, int>(1, 0x04), { 1, 0x80 }, { 22, 1 }, { 27, 0x40 } }) { g = a.sealed(0xc0, kReason7, 41); g[(size_t)e.first] |= (char)e.second; a.rx(g, kGood); }
	g = a.sealed(0xc0, kReason7, 41); memcpy(&g[4], kAll, 6); a.rx(g, kGood);
	a.rx(a.sealed(0xc0, {}, 41).substr(0, 31), kGood);
	a.run(500);
	T(a.joined() && a.count(0xd0) == asked, "a frame that proves nothing was believed or answered");
	a.ours(0xc0, kReason4);
	a.run(50);
	T(!a.joined() && a.cl.reason == 4, "the access point's own deauthentication is not obeyed");
}

static void group(const FakeCard &c)
{
	Ap a(c, kRequired, 1);
	T(a.join() == kWiFiOK, "join");
	a.rekeyGroup(); a.run(300);
	a.rekeyPair(); a.run(300);
	T(a.up && a.joined(), "new keys");
	a.pn = 0;                                       /* the new key's numbers start again */
	a.ours(0xd0, B({ 8, 0, 0x55, 0x66 }));
	a.run(50);
	const Sent *s = a.last(0xd0);
	T(s && s->marked && s->sealed && s->body == B({ 8, 1, 0x55, 0x66 }), "the access point's question after a new key has no protected answer");
	a.rx(a.signedGroup(0xd0, kSwitch, 5, 1));
	T(a.b->csaAt != 0, "a channel switch under the new group key is not believed");
	a.b->csaAt = 0;
	a.rx(a.signedGroup(0xd0, kSwitch, 5, 1));
	T(a.b->csaAt == 0, "the same frame twice");
	a.rx(a.signedGroup(0xc0, kReason4, 5, 2));
	a.run(50);
	T(!a.joined(), "a genuine deauthentication for everybody is not obeyed");
}

static void leaving(const FakeCard &c)
{
	Ap a(c, kRequired, 1);
	T(a.join() == kWiFiOK, "join");
	T(a.b->pmf.igtk[0].set && !memcmp(a.b->pmf.igtk[0].key, a.igtk[0], 16), "no key to wipe");
	a.in(1, [&a] { a.b->post(EV_SA_ASK); });
	size_t before = a.cmds.size();
	a.b->doDisconnect(3, true);
	const Sent *s = a.last(0xc0);
	T(s && s->marked && s->sealed && s->body == B({ 3, 0 }), "our own goodbye is not protected");
	(void)before;
	auto wiped = [&a] { for (auto &k : a.b->pmf.igtk) for (uint8_t x : k.key) if (x) return false; return !a.b->pmf.on && !a.b->pmf.keyed; };
	T(wiped(), "the management key is still in memory after leaving");
	T(a.join() == kWiFiOK, "join again");
	a.b->dropDevice(kWiFiErrIO);                    /* asleep, or the firmware is gone */
	T(wiped(), "the management key is still in memory after sleep");
}

/* the access point has lost our state: its clear deauthentication is true, and only its silence shows that */
static void forgotten(const FakeCard &c)
{
	Ap a(c, kRequired, 1);
	T(a.join() == kWiFiOK, "join");
	a.answers = false;
	uint64_t t = nowMs();
	a.clear(0xc0, B({ 6, 0 }));
	a.run(900);
	T(a.joined(), "gone after %llu ms without an answer", (unsigned long long)(nowMs() - t));
	a.run(600);
	T(!a.joined() && a.count(0xd0) == 5, "after 1.5 s without an answer: link state %u, %u questions", a.b->linkState, a.count(0xd0));
	a.answers = true;
	T(a.join() == kWiFiOK, "the next join");
}

static void scanning(const FakeCard &c)
{
	Ap a(c, kRequired, 1);
	T(a.join() == kWiFiOK, "join");
	uint64_t t = nowMs();
	a.b->scanning = true;
	a.in(100, [&a] { a.clear(0xc0, kReason7); });
	a.in(4000, [&a] { a.b->post(EV_SCAN_DONE); });
	T((a.b->waitScan(EV_SCAN_DONE, 8000) & EV_SCAN_DONE) && nowMs() - t >= 3900, "a forged frame ends a scan after %llu ms", (unsigned long long)(nowMs() - t));
	a.run(300);
	T(a.joined() && a.count(0xd0) == 1, "the question after the scan");
	t = nowMs();
	a.in(100, [&a] { a.ours(0xd0, B({ 8, 0, 7, 9 })); });
	a.b->waitScan(EV_SCAN_DONE, 8000);
	a.run(20);
	const Sent *s = a.last(0xd0);
	T(s && s->body == B({ 8, 1, 7, 9 }) && s->marked && s->sealed && s->at - t < 300, "the access point's question during a scan waits %llu ms", (unsigned long long)(s ? s->at - t : 0));
}

static void again(const FakeCard &c)
{
	const Bytes tie = B({ 56, 5, 3, 0xe8, 3, 0, 0 });       /* 1000 TU */
	Ap a(c, kRequired, 1);
	uint64_t t = nowMs();
	a.refuse = 1; a.refuseIes = tie;
	T(a.join() == kWiFiOK && nowMs() - t >= 1024 && nowMs() - t < 1500, "an access point that holds the old association: %llu ms", (unsigned long long)(nowMs() - t));
	a.b->doDisconnect(3, true);
	t = nowMs(); a.sent.clear(); a.refuse = 100; a.refuseIes = B({ 56, 5, 3, 0xff, 0xff, 0xff, 0xff });
	WaitLimit refusal("repeated association refusal", 5000);
	T(a.join() == kWiFiErrAuth && a.count(0x00) == 3 && nowMs() - t < 5000, "refused for ever: %u requests, %llu ms", a.count(0x00), (unsigned long long)(nowMs() - t));
	refusal.finish();
	t = nowMs(); a.sent.clear(); a.refuseIes = {};
	T(a.join() == kWiFiErrAuth && a.count(0x00) == 1, "refused without a time: %u requests", a.count(0x00));
	a.refuseIes = tie; a.sent.clear();
	a.in(400, [&a] { a.b->quitting = true; a.b->post(EV_QUIT); });
	t = nowMs();
	T(a.join() != kWiFiOK && nowMs() - t < 700 && a.b->linkState == kLinkDown, "being switched off waits %llu ms", (unsigned long long)(nowMs() - t));
	a.b->quitting = false;
}
static void refused(const FakeCard &c)
{
	Ap o(c, kPlain, 1);
	o.refuse = 100; o.refuseIes = B({ 56, 5, 3, 0xe8, 3, 0, 0 });
	T(o.join() == kWiFiErrAuth && o.count(0x00) == 1, "a network without protection that says 30");
}

/* the newer firmware's station command says whether protection was agreed, if it knows the field */
static void station(const FakeCard &c)
{
	if (c.device != 0x2725) return;
	for (int i = 0; i < 4; i++) {
		Ap a(c, i & 1 ? kRequired : kPlain, 1);
		T(a.join() == kWiFiOK, "join");
		if (i & 2) a.b->fw.capa[114 / 32] |= 1u << 114 % 32; else a.b->fw.capa[114 / 32] &= ~(1u << 114 % 32);
		a.b->mldStaConfig(true);
		a.b->mld = false;
		bool m = false;
		for (auto &k : a.cmds) if (k.id == WIDE_ID(MAC_CONF_GROUP, STA_CONFIG_CMD)) m = ((const iwl_sta_cfg_cmd_v1 *)k.b.data())->mfp;
		T(m == (i == 3), "the station command's protection, case %d: %d", i, m);
	}
}
#endif

int main(int argc, char **argv)
{
	kitQuiet = !getenv("LOUD");
	for (auto &c : cardList(argc > 1 ? argv[1] : nullptr)) {
		card = c.name;
#ifdef PLAIN_ONLY                                       /* print it, to compare two versions of the driver */
		for (Net n : { kPlain, kOptional }) { Bytes s = plain(c, n, -1); fwrite(s.data(), 1, s.size(), stderr); }
#else
		Bytes off = plain(c, kPlain, -1);
		T(off.size() > 2000 && off == plain(c, kPlain, 1), "a plain network sees the switch");
		T(off == plain(c, kPlain, 0), "anxwifi_pmf=0");
		T(plain(c, kOptional, 0).size() == off.size(), "a network with optional protection, switch off");
		T(plain(c, kOptional, -1) == plain(c, kOptional, 0), "a network with optional protection sees that we could");
		joins(c); silence(c); forged(c); group(c); leaving(c); forgotten(c); scanning(c); again(c); refused(c); station(c);
#endif
	}
	printf("test_pmf_drv: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
