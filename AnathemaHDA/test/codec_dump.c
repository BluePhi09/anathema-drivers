// Runs azalia/ on the build host against a codec as Linux's /proc/asound/card0/codec#0 shows it, and prints what it chooses:
// which DAC for which jack, which ADC for which input, pins, amplifiers. test/run.sh checks it for the ALC1220.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/types.h>
#undef major
#include "azalia.h"
static struct { uint32_t w, pin, cfg, ai, ao, pcm, ctl, eapd, sel, conv, fmt, unsol; int nc, c[16]; uint8_t in[16][2], out[2]; int ampi; } n[0x80];
static int first = 2, last; static uint32_t vid;
void *az_alloc(size_t s) { return calloc(1, s + 16); } void az_free(void *p) { (free)(p); }
int azalia_comresp(const codec_t *c, nid_t nid, uint32_t v, uint32_t p, uint32_t *r) {
	uint32_t x = 0;
	switch (v) {
	case 0xf00: if (nid == 0) x = p == 0 ? vid : p == 4 ? 0x10001 : 0; else if (nid == 1) x = p == 4 ? first << 16 | (last - first + 1) : p == 5 ? 1 : p == 0xa ? 0xe05f0 : p == 0xb;
		else switch (p) { case 9: x = n[nid].w; break; case 0xa: x = n[nid].pcm; break; case 0xb: x = 1; break; case 0xc: x = n[nid].pin; break; case 0xd: x = n[nid].ai; break; case 0x12: x = n[nid].ao; break; case 0xe: x = n[nid].nc; } break;
	case 0xf02: for (int i = 0; i < 4 && (int)p + i < n[nid].nc; i++) x |= n[nid].c[p + i] << 8 * i; break;
	case 0xf01: x = n[nid].sel; break; case 0x701: n[nid].sel = p; break; case 0xf1c: x = n[nid].cfg; break; case 0xf07: x = n[nid].ctl; break; case 0x707: n[nid].ctl = p; break;
	case 0x71c: case 0x71d: case 0x71e: case 0x71f: n[nid].cfg = (n[nid].cfg & ~(0xffu << 8 * (v - 0x71c))) | p << 8 * (v - 0x71c); break;
	case 0xf0c: x = n[nid].eapd; break; case 0x70c: n[nid].eapd = p; break;
	case 0xb00: { int s = !(p & 0x2000); x = p & 0x8000 ? n[nid].out[s] : n[nid].in[p & 15][s]; break; }
	case 0x300: for (int s = 0; s < 2; s++) if (p & (s ? 0x1000 : 0x2000)) { if (p & 0x8000) n[nid].out[s] = p; if (p & 0x4000) n[nid].in[(p >> 8) & 15][s] = p; } break;
	}
	if (r) *r = x; return 0;
}
static uint32_t amp(const char *l) { unsigned o, s, t, m; return sscanf(strstr(l, "ofs="), "ofs=%x, nsteps=%x, stepsize=%x, mute=%u", &o, &s, &t, &m) == 4 ? m << 31 | t << 16 | s << 8 | o : 0; }
static void widgets(const codec_t *c) {
	for (int i = 0; i < 0x40; i++) if (n[i].w) printf("%02x cfg %08x ctl %02x sel %d eapd %d out %02x in %02x %02x %02x %s class %d\n", i, n[i].cfg, n[i].ctl, n[i].sel, n[i].eapd, n[i].out[0], n[i].in[0][0], n[i].in[1][0], n[i].in[2][0], c->w[i].enable ? c->w[i].name : "-", c->w[i].mixer_class);
}
int main(int a, char **v) {
	FILE *f = fopen(v[1], "r"); char l[400]; int k = 0, conn = 0; unsigned x, y;
	while (fgets(l, sizeof l, f)) {
		if (conn) { char *q = l; unsigned z; int u; while (sscanf(q, " 0x%x%n", &z, &u) == 1) { n[k].c[n[k].nc++] = z; q += u; if (*q == '*') q++; } conn = 0; continue; }
		if (sscanf(l, "Vendor Id: %x", &x) == 1) vid = x;
		if (sscanf(l, "Node 0x%x", &x) == 1) { k = last = x; n[k].w = strtoul(strstr(l, "wcaps") + 6, 0, 16); }
		if (!k) continue;
		if (strstr(l, "Amp-In caps: ofs")) n[k].ai = amp(l); if (strstr(l, "Amp-Out caps: ofs")) n[k].ao = amp(l);
		if (sscanf(l, "    rates [%x", &x) == 1) n[k].pcm |= x; if (sscanf(l, "    bits [%x", &x) == 1) n[k].pcm |= x << 16;
		if (sscanf(l, "  Pincap %x", &x) == 1) n[k].pin = x; if (sscanf(l, "  Pin Default %x", &x) == 1) n[k].cfg = x; if (strstr(l, "  Connection:")) conn = 1;
	}
	codec_t c = { .az = (void *)&c, .subid = 0x87241043 }; int e = azalia_codec_init(&c); printf("init %d: %s type %d\n", e, c.name, c.codec_type); if (e) return 1; printf("default %d\n", azalia_mixer_default(&c));
	for (int i = 0; i < c.nopins; i++) printf("out %02x dac %02x prio %x %s\n", c.opins[i].nid, c.opins[i].conv, c.opins[i].prio, c.w[c.opins[i].nid].name);
	for (int i = 0; i < c.nipins; i++) printf("in %02x adc %02x prio %x %s\n", c.ipins[i].nid, c.ipins[i].conv, c.ipins[i].prio, c.w[c.ipins[i].nid].name);
	for (int g = 0; g < c.dacs.ngroups; g++) { printf("dacs%d:", g); for (int i = 0; i < c.dacs.groups[g].nconv; i++) printf(" %02x", c.dacs.groups[g].conv[i]); puts(""); }
	for (int g = 0; g < c.adcs.ngroups; g++) { printf("adcs%d:", g); for (int i = 0; i < c.adcs.groups[g].nconv; i++) printf(" %02x", c.adcs.groups[g].conv[i]); puts(""); }
	printf("fhp %02x dac %02x speaker %d mic %d input mixer %02x; sense", c.fhp, c.fhp_dac, c.speaker, c.mic, c.input_mixer); for (int i = 0; i < c.nsense_pins; i++) printf(" %02x", c.sense_pins[i]);
	printf("\nvolume group:"); for (int i = 0; i < c.playvols.nslaves; i++) if (c.playvols.cur >> i & 1) printf(" %02x", c.playvols.slaves[i]); printf("\nmixers %d\n", c.nmixers);
	widgets(&c);
	// a sleep: what drivers and firmware wrote is gone
	for (int i = 0; i < 0x80; i++) { n[i].ctl = n[i].eapd = n[i].sel = 0; memset(n[i].in, 0, sizeof n[i].in); memset(n[i].out, 0, sizeof n[i].out); if (n[i].cfg) n[i].cfg = 0x411111f0; }
	printf("resume %d %d\n", azalia_resume_codec(&c), azalia_mixer_default(&c)); widgets(&c);
}
