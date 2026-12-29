/*
 * on_model.c: the driver as a Linux program on a QEMU device model of its card, without a guest: registers, configuration space and
 * the model's clock over QEMU's test socket, the guest's memory as a file that both sides map, the interrupt message as a write into
 * it. Finds the card, starts it, scans, joins the open network NET (default anathema-open) and pings the gateway. Seconds instead of
 * a macOS start. on_model.sh builds and runs it.
 * QEMU_TEST=PROGRAM, DEV="rtl8723be,...", ID=0xb723, RAM=file, PINGS=number, LOUD=1 for the driver's lines
 * NO_TICK=1: without the kext's look at the card every 100 ms
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#define SENT_EXTERN
#include "../host/unset.h"
#include "../../src/rtw88/rtw88_sta.c"
#include "../rtw89/os_host.h"
int printf(const char *, ...); void exit(int) __attribute__((noreturn)); char *getenv(const char *); int usleep(unsigned); int atoi(const char *);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *); long strtol(const char *, char **, int); int snprintf(char *, size_t, const char *, ...);
int open(const char *, int, ...); void *mmap(void *, size_t, int, int, int, long); long read(int, void *, size_t); long write(int, const void *, size_t);
int bridge_start(int *in, int *out);			/* on_model_qemu.c: starts QEMU */

#define RAM_SIZE (256u << 20)
#define MSI_AT 0x100000u
#define BAR_AT 0xc0000000u
#define FN 0x80002800u					/* 00:05.0 */
static u8 *ram; static int qin, qout; static u64 stepped; static u32 accesses, wrong;

static u64 ask(const char *fmt, u32 a, u32 b)
{
	char line[128], *p = line; long n; int len = snprintf(line, sizeof line, fmt, a, b);
	if (write(qin, line, (size_t)len) != len) { printf("FAIL QEMU is gone\n"); exit(1); }
	for (;;) {
		p = line;
		do { n = read(qout, p, 1); if (n != 1) { printf("FAIL QEMU is gone\n"); exit(1); } } while (*p++ != '\n' && p < line + sizeof line - 1);
		*p = 0;
		if (!memcmp(line, "OK", 2)) return line[2] == ' ' ? (u64)strtol(line + 3, NULL, 16) : 0;
		if (!memcmp(line, "FAIL", 4) || !memcmp(line, "ERR", 3)) { printf("FAIL qtest: %s", line); exit(1); }
	}
}
/* the driver's pauses are skipped on the host's clock: the model's follows it. With the card lock */
static void follow(void)
{
	u64 now = rtw_os_now_ns();
	if (!stepped) stepped = now;
	for (; now > stepped; stepped += min_t(u64, now - stepped, 1000000000)) ask("clock_step %u\n", (u32)min_t(u64, now - stepped, 1000000000), 0);
}
static u32 peek(u32 a, int size) { return (u32)ask(size == 1 ? "readb 0x%x\n" : size == 2 ? "readw 0x%x\n" : "readl 0x%x\n", BAR_AT + a, 0); }
static void poke(u32 a, int size, u32 v) { ask(size == 1 ? "writeb 0x%x 0x%x\n" : size == 2 ? "writew 0x%x 0x%x\n" : "writel 0x%x 0x%x\n", BAR_AT + a, v); }
static u32 place(const volatile void *p, int size)
{
	u32 a = (u32)((const volatile char *)p - host_bar);
	if (!host_locked()) { wrong++; printf("FAIL access of %x without the lock\n", a); }
	if (a >= 0x4000 || a % (u32)size) { wrong++; printf("FAIL access of %x, %d bytes\n", a, size); a = 0; }
	accesses++; follow();
	return a;
}
u32 host_mmio_read(const volatile void *p, int size)
{
	u32 a = place(p, size), v = peek(a, size);
	return v;
}
void host_mmio_write(volatile void *p, int size, u32 v)
{
	u32 a = place(p, size);
	poke(a, size, v);
}
u32 __wrap_r88_rtw_os_cfg_read(void *os, int off, int size) { u32 v; ask("outl 0xcf8 0x%x\n", FN | ((u32)off & 0xfc), 0); v = (u32)ask("inl 0xcfc\n", 0, 0) >> (off & 3) * 8; return size == 4 ? v : v & ((1u << size * 8) - 1); }
void __wrap_r88_rtw_os_cfg_write(void *os, int off, int size, u32 v)
{
	ask("outl 0xcf8 0x%x\n", FN | ((u32)off & 0xfc), 0);
	ask(size == 1 ? "outb 0x%x 0x%x\n" : size == 2 ? "outw 0x%x 0x%x\n" : "outl 0x%x 0x%x\n", 0xcfc + ((u32)off & 3), v);
}
void __wrap_r88_rtw_os_bus_master(void *os, bool on) { u32 c = __wrap_r88_rtw_os_cfg_read(NULL, 4, 2); __wrap_r88_rtw_os_cfg_write(NULL, 4, 2, on ? c | 4 : c & ~4u); host_master = on; }
size_t __wrap_r88_rtw_os_bar_len(void *os) { return 0x4000; }
static struct piece { u32 at, n; } pieces[4096];
void *__wrap_r88_rtw_os_dma_alloc(size_t n, u64 *bus, void **handle)
{
	static u32 next = 16u << 20; u32 i = 0, tries = 0;
	n = (n + 4095) & ~4095ull;
again:	if (next + n > RAM_SIZE) { next = 16u << 20; if (tries++) return NULL; }
	for (i = 0; i < 4096; i++) if (pieces[i].n && next < pieces[i].at + pieces[i].n && pieces[i].at < next + n) { next = pieces[i].at + pieces[i].n; goto again; }
	for (i = 0; pieces[i].n; i++) if (i == 4095) return NULL;
	pieces[i] = (struct piece){ next, (u32)n }; *bus = next; *handle = &pieces[i]; next += (u32)n + 4096;
	memset(ram + pieces[i].at, 0, n);
	return ram + pieces[i].at;
}
void __wrap_r88_rtw_os_dma_free(void *h) { struct piece *p = h; memset(ram + p->at, 0xdb, p->n); p->n = 0; }

static u32 irqs; static volatile u32 beacons, answers, bad_answers, ended, died, lost; static u32 seen_ch; static int scan_error;
static u8 reply[512]; static volatile size_t reply_len; static u8 bss_frame[1024]; static volatile size_t bss_len; static int bss_ch; static const char *net;
static void *irq_thread(void *x)
{
	u64 next = 0; bool tick = !getenv("NO_TICK");		/* the kext looks every 100 ms, interrupt or not */
	for (;; usleep(200)) {
		rtw_os_lock(); follow();
		bool due = tick && rtw_os_now_ns() >= next; if (due) next = rtw_os_now_ns() + 100000000;
		bool line = *(volatile u32 *)(ram + MSI_AT);
		*(volatile u32 *)(ram + MSI_AT) = 0;
		if (line || due || host_kicked) { host_kicked = 0; irqs += line; int r = rtw_lnx_interrupt(line || due); while (r & RTW_LNX_MORE) { rtw_os_unlock(); rtw_os_lock(); r = rtw_lnx_interrupt(0); } }
		rtw_os_unlock();
	}
	return NULL;
}
static void ev_scan(void *c, int e) { scan_error = e; ended++; }
static void ev_mgmt(void *c, const u8 *f, size_t len, int sig, int ch)
{
	if ((f[0] == 0x80 || f[0] == 0x50) && len > 38) {
		size_t l = f[37]; beacons++;
		for (size_t i = 36; i + 2 < len; i += 2 + f[i + 1]) if (f[i] == 3 && f[i + 1] == 1) { ch = f[i + 2]; break; }	/* the channel it names, as the kext does: the driver learns of a change a little late */
		if (!(seen_ch >> ch & 1)) { seen_ch |= 1u << ch; printf("  channel %d: %.*s, %d dBm\n", ch, (int)l, f + 38, sig); }
		if (l == strlen(net) && !memcmp(f + 38, net, l) && len <= sizeof bss_frame) { memcpy(bss_frame, f, len); bss_ch = ch; bss_len = len; }
	} else if (len <= sizeof reply && (f[0] == 0xb0 || f[0] == 0x10)) { memcpy(reply, f, len); reply_len = len; }
	else if (f[0] == 0xc0 || f[0] == 0xa0) { printf("  sent away, reason %d\n", f[24]); lost++; }
}
static u8 gateway[6]; static volatile bool arp;
static void ev_data(void *c, const u8 eth[14], const u8 *p, size_t len)
{
	if (eth[12] == 8 && eth[13] == 6 && len >= 28 && p[7] == 2) { memcpy(gateway, p + 8, 6); arp = true; }
	if (eth[12] == 8 && eth[13] == 0 && len >= 28 && p[9] == 1 && p[20] == 0) { len = min_t(size_t, len, (size_t)p[2] << 8 | p[3]);	/* the rest is padding */
		 bool good = true; for (size_t k = 28; k < len; k++) good &= p[k] == (u8)(k * 7 + p[27]); if (good) answers++; else bad_answers++; }
}
static void ev_fatal(void *c) { died++; } static void ev_space(void *c) {} static void ev_lost(void *c) { lost++; } static void ev_radio(void *c, int o) { printf("  radio switch: %s\n", o ? "off" : "on"); }
static const struct rtw_sta_events ev = { .scan_done = ev_scan, .beacon_loss = ev_lost, .mgmt = ev_mgmt, .data = ev_data, .tx_space = ev_space, .fatal = ev_fatal, .radio_switch = ev_radio };
static void stop(const char *what, int r) { printf("FAIL %s: %d; the driver's last word: %s; %u accesses\n", what, r, host_last, accesses); exit(1); }
#define UNTIL(c, ms) ({ for (int i_ = 0; i_ < (ms) && !(c); i_++) usleep(1000); (c); })
static u16 sum(const u8 *p, size_t n) { u32 s = 0; for (size_t i = 0; i < n; i += 2) s += (u32)p[i] << 8 | (i + 1 < n ? p[i + 1] : 0); while (s >> 16) s = (s & 0xffff) + (s >> 16); return (u16)~s; }

int main(void)
{
	unsigned long t; int r, pings = getenv("PINGS") ? atoi(getenv("PINGS")) : 200; u16 id = (u16)strtol(getenv("ID") ?: "0xb723", NULL, 16);
	int fd = open(getenv("RAM"), 2); u8 mac[6]; char fw[32]; unsigned bands; u32 cap;
	host_fw_dir = getenv("RTW88_FW"); host_quiet = !getenv("LOUD"); net = getenv("NET") ?: "anathema-open";
	ram = mmap(NULL, RAM_SIZE, 3, 1, fd, 0); if (fd < 0 || ram == (void *)-1) { printf("FAIL no RAM file\n"); return 1; }
	bridge_start(&qin, &qout);
	for (int i = 0; i < 6; i++) __wrap_r88_rtw_os_cfg_write(NULL, 0x10 + 4 * i, 4, i == 0 ? 0xc001 : i == 2 ? BAR_AT : 0);
	__wrap_r88_rtw_os_cfg_write(NULL, 4, 2, 7);
	if (__wrap_r88_rtw_os_cfg_read(NULL, 2, 2) != id) stop("no such card", 0);
	for (cap = __wrap_r88_rtw_os_cfg_read(NULL, 0x34, 1); cap && __wrap_r88_rtw_os_cfg_read(NULL, (int)cap, 1) != 5; ) cap = __wrap_r88_rtw_os_cfg_read(NULL, (int)cap + 1, 1);
	if (!cap) stop("no MSI", 0);
	{ bool wide = __wrap_r88_rtw_os_cfg_read(NULL, (int)cap + 2, 2) & 0x80;
	  __wrap_r88_rtw_os_cfg_write(NULL, (int)cap + 4, 4, MSI_AT); if (wide) __wrap_r88_rtw_os_cfg_write(NULL, (int)cap + 8, 4, 0);
	  __wrap_r88_rtw_os_cfg_write(NULL, (int)cap + (wide ? 12 : 8), 2, 0x41); __wrap_r88_rtw_os_cfg_write(NULL, (int)cap + 2, 2, 1); }
	rtw_lnx_start(); host_threads(); pthread_create(&t, NULL, irq_thread, NULL);
	r = rtw_sta_probe(NULL, 0x10ec, id, 0x10ec, id, &ev, NULL); if (r) stop("find the card", r);
	rtw_sta_info(mac, fw, &bands); printf("ok   found: firmware %s, address %02x:%02x:%02x:%02x:%02x:%02x, %u accesses\n", fw, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], accesses);
	if (rtw_sta_radio_off()) stop("the radio is switched off", 0);
	r = rtw_sta_start(NULL); if (r) stop("start", r);
	printf("ok   started, %u accesses\n", accesses);
	for (int round = 0; round < 2; round++) {
		struct rtw_sta_scan all = { 0 }; beacons = seen_ch = 0; ended = 0; bss_len = 0;
		r = rtw_sta_scan(&all); if (r) stop("scan", r);
		if (!UNTIL(ended, 30000) || scan_error) stop("the scan's end", scan_error);
		printf("%s scan: %u beacons, %u interrupts\n", beacons ? "ok  " : "FAIL", beacons, irqs); if (!bss_len) stop("the network was not heard", 0);
		struct rtw_sta_bss b = { .channel = (u8)bss_ch, .beacon_int = get_unaligned_le16(bss_frame + 32), .capability = get_unaligned_le16(bss_frame + 34), .ies = bss_frame + 36, .ies_len = bss_len - 36 };
		memcpy(b.bssid, bss_frame + 16, 6); u8 body[512] = { 0, 0, 1, 0, 0, 0 };
		u64 began = rtw_os_now_ns(); r = rtw_sta_join(&b); if (r) stop("join", r);
		printf("  the way to the channel took %u ms\n", (u32)((rtw_os_now_ns() - began) / 1000000));
		reply_len = 0; r = rtw_sta_tx_mgmt(0xb0, body, 6); if (r < 0 || !UNTIL(reply_len, 3000) || reply[0] != 0xb0 || reply[28]) stop("authentication", r);
		r = rtw_sta_authenticated(); if (r) stop("authenticated", r);
		int len = rtw_sta_assoc_body(body, sizeof body, (const u8 *)net, strlen(net), NULL, 0); if (len < 0) stop("association request", len);
		reply_len = 0; r = rtw_sta_tx_mgmt(0, body, (size_t)len); if (r < 0 || !UNTIL(reply_len, 3000) || reply[0] != 0x10 || reply[26]) stop("association", r);
		r = rtw_sta_associated(get_unaligned_le16(reply + 28) & 0x3fff, reply + 30, reply_len - 30); if (r) stop("associated", r);
		r = rtw_sta_authorize(); if (r) stop("authorize", r);
		printf("ok   joined %s on channel %d\n", net, bss_ch);
		u8 e[1514] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, [12] = 8, 6, 0, 1, 8, 0, 6, 4, 0, 1 }; memcpy(e + 6, mac, 6); memcpy(e + 22, mac, 6); memcpy(e + 28, (u8[]){ 10, 0, 9, 15 }, 4); memcpy(e + 38, (u8[]){ 10, 0, 9, 2 }, 4);
		arp = false; for (int i = 0; i < 5 && !arp; i++) { rtw_sta_tx(e, 60); UNTIL(arp, 1000); } if (!arp) stop("the gateway does not answer", 0);
		answers = bad_answers = 0;
		for (int i = 0; i < pings; i++) {
			size_t l = 14 + 28 + (size_t)(i * 37 % 1460); u32 had = answers; memset(e, 0, sizeof e); memcpy(e, gateway, 6); memcpy(e + 6, mac, 6); e[12] = 8;
			u8 *p = e + 14; size_t n = l - 14; p[0] = 0x45; p[2] = (u8)(n >> 8); p[3] = (u8)n; p[8] = 64; p[9] = 1; memcpy(p + 12, (u8[]){ 10, 0, 9, 15, 10, 0, 9, 2 }, 8);
			u16 s = sum(p, 20); p[10] = (u8)(s >> 8); p[11] = (u8)s; p[20] = 8; p[25] = 1; p[26] = (u8)(i >> 8); p[27] = (u8)i; for (size_t k = 28; k < n; k++) p[k] = (u8)(k * 7 + p[27]);
			s = sum(p + 20, n - 20); p[22] = (u8)(s >> 8); p[23] = (u8)s;
			while (rtw_sta_tx(e, l) == -EBUSY) usleep(500);
			UNTIL(answers != had, 2000);
		}
		printf("%s %u of %d pings answered, %u wrong\n", (int)answers == pings && !bad_answers ? "ok  " : "FAIL", answers, pings, bad_answers); wrong += (int)answers != pings || bad_answers;
		{ struct rtw_sta_state c; rtw_sta_poll(); rtw_sta_get(&c);
		  printf("  %llu frames for macOS, %llu dropped (%u had come before, %u in clear text, %u in pieces, %u ahead of the keys), %llu replayed\n", c.rx_frames, c.rx_dropped, c.rx_twice, c.rx_clear, c.rx_pieces, c.rx_early, c.rx_replayed); }
		rtw_sta_leave(3);
		if (!round) { rtw_sta_stop(); r = rtw_sta_start(NULL); if (r) stop("start again", r); printf("ok   stopped and started again\n"); }
	}
	rtw_sta_stop(); rtw_sta_remove(); rtw_os_lock();
	printf("%s all taken down: %u accesses, %u interrupts, firmware died %u, link lost %u, wrong %u, complaints of the driver: see LOUD=1 (%u lines)\n", wrong || died ? "FAIL" : "ok  ", accesses, irqs, died, lost, wrong, host_logs);
	exit(wrong || died);
}
