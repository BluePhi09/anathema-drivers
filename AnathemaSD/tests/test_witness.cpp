// SPDX-License-Identifier: MIT
// src/witness.cpp: does it see that a card was written elsewhere, does it stay quiet otherwise, does it end with nonsense on the card?
// Without arguments: small layouts made here. With `pairs DIR`: card images and the changes a genuine macOS made to them.
#include "../src/witness.h"
#include <algorithm>
#include <dirent.h>
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string.h>
#include <vector>

static const char *test = "";
#define NEED(c) do { if (!(c)) { printf("FAIL %s: line %d: %s\n", test, __LINE__, #c); exit(1); } } while (0)
static uint64_t now = 1;
uint64_t sdNow() { return now; }
void sdDelay(uint32_t us) { now += us; }
void sdSleep(uint32_t ms) { now += ms * 1000; }
void sdLog(const char *, ...) {}
bool sdHurry(struct sd_os *) { return false; }

typedef std::vector<uint8_t> Bytes;
struct Host : SDHost {
	Bytes mem; std::map<uint32_t, Bytes> over;              // `over`: what the other PC wrote
	Bytes buf = Bytes(SDCARD_CHUNK);
	uint32_t max = 128, reads = 0, cmds = 0; int failAt = -1; bool out = false, count = false; std::map<uint32_t, int> seen;
	bool present() override { return !out; } bool cardChanged() override { return false; } bool writable() override { return true; }
	int power(bool) override { return 0; } int clock(uint32_t, bool) override { return 0; } void width4(bool) override {}
	uint8_t *buffer() override { return buf.data(); } uint32_t maxBytes() override { return max * 512; } bool canHighSpeed() override { return false; }
	int attach() override { return 0; } int start() override { return 0; } bool answers() override { return true; } bool started() override { return true; } void quiet() override {} void idleWait(uint32_t) override {} bool interrupted() override { return false; }
	uint32_t blocks() const { return (uint32_t)(mem.size() / 512); }
	int command(sd_cmd *c) override {
		auto put = [&](int s, int l, uint32_t v) { for (int i = 0; i < l; i++) if (v >> i & 1) c->resp[(s + i - 8) / 32] |= 1U << (s + i - 8) % 32; };
		if (out) return SD_ENXIO;
		cmds++; now += 200;
		switch (c->op) {
		case 0: case 7: case 13: case 55: c->resp[0] = 4 << 9 | 1 << 8 | 1 << 5; return 0;
		case 8: c->resp[0] = c->arg; return 0;
		case 41: c->resp[0] = 0xc0ff8000; return 0;
		case 2: case 10: put(96, 8, 'T'); return 0;
		case 3: c->resp[0] = 0xabcd0000; return 0;
		case 9: put(126, 2, 1); put(48, 22, blocks() / 1024 - 1); put(84, 12, 0x5b5); return 0;
		case 51: memset(buf.data(), 0, 8); return 0;
		case 12: c->resp[0] = 4 << 9 | 1 << 8; return 0;
		case 17: case 18: break;
		default: printf("FAIL %s: command %u\n", test, c->op); exit(1);         // also every write
		}
		NEED(c->blocks && c->blocks <= max && (uint64_t)c->arg + c->blocks <= blocks());
		if (failAt >= 0 && (uint32_t)failAt >= c->arg && (uint32_t)failAt < c->arg + c->blocks) return SD_EIO;
		memcpy(buf.data(), &mem[(size_t)c->arg * 512], c->blocks * 512);
		for (auto it = over.lower_bound(c->arg); it != over.end() && it->first < c->arg + c->blocks; ++it) memcpy(&buf[(it->first - c->arg) * 512], it->second.data(), 512);
		if (count) for (uint32_t i = 0; i < c->blocks; i++) seen[c->arg + i]++;
		reads += c->blocks; now += c->blocks * 25;              // 20 MB/s
		c->resp[0] = 4 << 9 | 1 << 8; return 0;
	}
};
struct Bench {
	Host h; SDCard c; SDWitness w;
	void up(size_t mb) { h.mem.resize(mb << 20); w.forget(); c.init(&h); NEED(c.identify() == 0 && c.blocks() == h.blocks()); }
	uint8_t *at(uint64_t b) { return &h.mem[b * 512]; }
	void take() { h.seen.clear(); h.reads = 0; NEED(w.take(&c, &h, 1000) == 0); NEED(h.reads == w.blocks()); }
	bool changed() { bool same; uint64_t where; int e = w.check(&c, &h, 5000, &same, &where); NEED(e == 0); return !same; }
	void write(uint32_t b, uint8_t x) { Bytes v(at(b), at(b) + 512); v[300] ^= x; h.over[b] = v; }
	bool sees(uint32_t b) { h.over.clear(); take(); NEED(!changed()); take(); write(b, 1); bool r = changed(); h.over.clear(); return r; }
};
static void p16(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; }
static void p32(uint8_t *p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }
static void b32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void mbr(Bench *B, uint32_t start) { uint8_t *p = B->at(0); p[450] = 12; p32(p + 454, start); p32(p + 458, 1); p[510] = 0x55; p[511] = 0xaa; }
static void fat32(Bench *B, uint32_t v, uint32_t size, uint32_t hint) { uint8_t *p = B->at(v); p16(p + 11, 512); p[13] = 8; p16(p + 14, 32); p[16] = 2; p32(p + 36, size); p32(p + 44, 2); p16(p + 48, 1);
	p[510] = 0x55; p[511] = 0xaa; p32(p + 512 + 492, hint); }

#define T(name) test = name; for (Bench *B = new Bench; B; delete B, B = nullptr, printf("ok   %s\n", name))
static int desk() {
	T("fat32") { B->up(256); mbr(B, 2048); fat32(B, 2048, 4000, 7); NEED(B->sees(0)); NEED(B->sees(2048)); NEED(B->sees(2049)); NEED(B->sees(2080)); NEED(B->sees(2080 + 3999));
		NEED(B->sees(2080 + 8000)); NEED(B->sees(2080 + 8007)); NEED(!B->sees(2080 + 8100)); }
	T("fat32, table longer than the limit") { B->up(256); mbr(B, 2048); fat32(B, 2048, 40000, 30000 * 128); NEED(B->sees(2080)); NEED(B->sees(2080 + 30000)); NEED(!B->sees(2080 + 20000)); NEED(B->w.blocks() < 8192 + 200); }
	T("fat16") { B->up(64); mbr(B, 64); uint8_t *p = B->at(64); p16(p + 11, 512); p[13] = 4; p16(p + 14, 1); p[16] = 2; p16(p + 17, 512); p16(p + 22, 100); p[510] = 0x55; p[511] = 0xaa;
		NEED(B->sees(65 + 99)); NEED(B->sees(65 + 200)); NEED(B->sees(65 + 231)); NEED(!B->sees(65 + 300)); }
	T("exfat") { B->up(256); mbr(B, 32768); uint8_t *p = B->at(32768); memcpy(p + 3, "EXFAT   ", 8); p32(p + 88, 4096); p32(p + 96, 5); p[108] = 9; p[109] = 6; p[510] = 0x55; p[511] = 0xaa;
		uint8_t *r = B->at(32768 + 4096 + 3 * 64); r[0] = 0x83; r[32] = 0x81; p32(r + 52, 2); p32(r + 56, 5000); NEED(B->sees(32768 + 4096)); NEED(B->sees(32768 + 4096 + 9)); NEED(!B->sees(32768 + 4096 + 10)); NEED(B->sees(32768 + 4096 + 3 * 64)); }
	T("exfat, small pieces") { B->h.max = 8; B->up(256); mbr(B, 32768); uint8_t *p = B->at(32768); memcpy(p + 3, "EXFAT   ", 8); p32(p + 88, 4096); p32(p + 96, 5); p[108] = 9; p[109] = 6; p[510] = 0x55; p[511] = 0xaa;
		uint8_t *r = B->at(32768 + 4096 + 3 * 64); r[0] = 0x83; r[32] = 0x81; p32(r + 52, 2); p32(r + 56, 5000); NEED(B->sees(32768 + 4096)); NEED(B->sees(32768 + 4096 + 3 * 64)); }
	T("more to note than there is room for: the first ones are kept") { B->h.max = 8; B->up(256); mbr(B, 2048); fat32(B, 2048, 8000, 7); NEED(B->sees(2048)); NEED(B->sees(2080)); NEED(B->w.blocks() <= SDWitness::ITEMS * 8); }
	T("gpt with every entry in use") { B->up(64); mbr(B, 1); B->at(0)[450] = 0xee; memcpy(B->at(1), "EFI PART", 8); p32(B->at(1) + 72, 2); p32(B->at(1) + 84, 128); for (int i = 0; i < 128; i++) { B->at(2)[i * 128] = 1; p32(B->at(2) + i * 128 + 32, 80 + 40 * i); }
		NEED(B->sees(80)); NEED(B->sees(80 + 40 * 7)); NEED(B->sees(33)); }
	T("gpt, hfs+") { B->up(64); mbr(B, 1); B->at(0)[450] = 0xee; memcpy(B->at(1), "EFI PART", 8); p32(B->at(1) + 72, 2); p32(B->at(1) + 84, 128); B->at(3)[0] = 1; p32(B->at(3) + 32, 80); uint8_t *p = B->at(82);
		memcpy(p, "H+", 2); b32(p + 4, 1 << 13); b32(p + 12, 3); b32(p + 40, 4096); b32(B->at(80 + 24), 1); b32(B->at(80 + 24) + 40, 1 << 20); NEED(B->sees(3)); NEED(B->sees(82)); NEED(B->sees(80 + 2048)); NEED(!B->sees(80 + 3000)); }
	T("apfs") { B->up(64); mbr(B, 40); uint8_t *p = B->at(40); memcpy(p + 32, "NXSB", 4); p32(p + 36, 4096); p32(p + 104, 50); p32(p + 112, 10); NEED(B->sees(40)); NEED(B->sees(40 + 80)); NEED(B->sees(40 + 80 + 399)); NEED(!B->sees(40 + 80 + 400)); }
	T("no partition table") { B->up(64); fat32(B, 0, 900, 0); NEED(B->sees(32 + 899)); }
	T("folders used in small requests stay through a long copy") { B->up(256); B->w.used(100003, 1); for (uint32_t b = 200000; b < 500000; b += 2048) B->w.used(b, 2048);
		NEED(B->sees(100000)); NEED(B->sees(100007)); NEED(!B->sees(100008)); for (uint32_t i = 0; i < 512; i++) B->w.used(300000 + 16 * i, 1); NEED(!B->sees(100003)); NEED(B->sees(300000)); }
	T("the ends of large requests") { B->up(256); B->w.used(200000, 2048); NEED(B->sees(200000)); NEED(B->sees(202047)); NEED(!B->sees(201000)); }
	T("neighbours in one go, nothing twice") { B->up(256); mbr(B, 2048); fat32(B, 2048, 4000, 7); for (uint32_t i = 0; i < 64; i++) B->w.used(300000 + 8 * (63 - i), 8); B->w.used(2080, 64); B->h.count = true; B->take(); for (auto &s : B->h.seen) NEED(s.second == 1);
		uint32_t c = B->h.cmds; NEED(!B->changed()); NEED(B->h.cmds - c < 2 * 60); }
	T("every size of a request the host can take") { for (uint32_t m : { 8u, 32u, 128u, 512u }) { Bench *b = new Bench; b->h.max = m; b->up(256); mbr(b, 2048); fat32(b, 2048, 4000, 7); NEED(b->sees(2080 + 3999)); NEED(b->sees(2080 + 8000)); delete b; } }
	T("time runs out before sleep") { B->up(256); mbr(B, 2048); fat32(B, 2048, 8000, 7); uint64_t t = now; NEED(B->w.take(&B->c, &B->h, 50) == 0); NEED(now - t < 80000); NEED(B->w.blocks() > 200 && B->w.blocks() < 8000); NEED(!B->changed()); }
	T("time runs out after waking: not the same") { B->up(256); mbr(B, 2048); fat32(B, 2048, 8000, 7); B->take(); bool same = true; uint64_t w; NEED(B->w.check(&B->c, &B->h, 50, &same, &w) == SD_ETIMEDOUT); NEED(!same); }
	T("can't be read before sleep: not the same") { B->up(256); mbr(B, 2048); fat32(B, 2048, 4000, 7); B->h.failAt = 3000; NEED(B->w.take(&B->c, &B->h, 1000) == SD_EIO); B->h.failAt = -1; bool same = true; uint64_t w; NEED(B->w.check(&B->c, &B->h, 1000, &same, &w) != 0); NEED(!same); }
	T("can't be read after waking: not the same") { B->up(256); mbr(B, 2048); fat32(B, 2048, 4000, 7); B->take(); B->h.failAt = 3000; bool same = true; uint64_t w; NEED(B->w.check(&B->c, &B->h, 5000, &same, &w) == SD_EIO); NEED(!same && w <= 3000); }
	T("pulled") { B->up(256); mbr(B, 2048); fat32(B, 2048, 4000, 7); B->take(); B->h.out = true; bool same = true; uint64_t w; NEED(B->w.check(&B->c, &B->h, 5000, &same, &w) == SD_ENXIO); NEED(!same); NEED(B->w.take(&B->c, &B->h, 1000) == SD_ENXIO); }
	T("a set is good for one sleep") { B->up(64); B->take(); NEED(!B->changed()); bool same = true; uint64_t w; NEED(B->w.check(&B->c, &B->h, 5000, &same, &w) != 0); NEED(!same); }
	T("another medium") { B->up(64); B->w.used(5000, 1); B->w.forget(); NEED(!B->sees(5000)); }
	srand(1);
	T("nonsense on the card") { B->up(64); static const uint32_t odd[] = { 0, 1, 2, 7, 8, 127, 128, 129, 255, 0x7fffffff, 0x80000000, 0xfffffffe, 0xffffffff, 131071, 131072 };
		for (int k = 0; k < 3000; k++) {
			memset(B->at(0), 0, 80 * 512); int kind = k % 5; uint32_t v = k % 3 ? 16 : 0; if (v) mbr(B, v);
			uint8_t *p = B->at(v);
			if (kind == 0) fat32(B, v, 4, 2);
			if (kind == 1) { memcpy(p + 3, "EXFAT   ", 8); p32(p + 88, 8); p32(p + 96, 3); p[108] = 9; p[109] = 1; p[510] = 0x55; p[511] = 0xaa; uint8_t *r = B->at(v + 10); r[0] = 0x81; p32(r + 20, 2); p32(r + 24, 99); r[32] = 0x81; }
			if (kind == 2) { memcpy(p + 1024, k & 64 ? "H+" : "HX", 2); b32(p + 1028, 1 << 13); b32(p + 1036, 3); b32(p + 1064, 4096); b32(B->at(v + 24), 1); b32(B->at(v + 24) + 40, 1 << 14); }
			if (kind == 3) { memcpy(p + 32, "NXSB", 4); p32(p + 36, 4096); p32(p + 104, 5); p32(p + 112, 2); }
			if (kind == 4) { mbr(B, 1); B->at(0)[450] = 0xee; memcpy(B->at(1), "EFI PART", 8); p32(B->at(1) + 72, 2); p32(B->at(1) + 84, 128); B->at(3)[0] = 1; p32(B->at(3) + 32, 16); }
			for (int n = rand() % 6; n > 0; n--) { uint32_t x = rand() % 4 ? odd[rand() % 15] : (uint32_t)rand(); uint8_t *q = B->at(0) + (rand() % 3 ? (rand() % 2 ? v * 512 : 0) + rand() % 1200 : rand() % (40 * 512)); if (rand() % 2) p32(q, x); else *q = (uint8_t)x; }
			for (int n = 0; n < 5; n++) B->w.used((uint64_t)odd[rand() % 15] << rand() % 9, odd[rand() % 15]);
			uint64_t t = now; NEED(B->w.take(&B->c, &B->h, 1000) == 0); NEED(now - t < 1200000); NEED(B->w.blocks() < 8192 + 6000); NEED(!B->changed());
		} }
	puts("all good");
	return 0;
}

// DIR/NAME.a = card before sleep, DIR/NAME.OP.b|y.diff = blocks changed elsewhere (number, 512 bytes)
static int pairs(const char *dir) {
	std::map<std::string, std::vector<std::string>> all; DIR *d = opendir(dir); NEED(d); int missed = 0, n = 0;
	while (dirent *e = readdir(d)) { std::string s = e->d_name; if (s.size() > 5 && s.substr(s.size() - 5) == ".diff") all[s.substr(0, s.find('.'))].push_back(s); }
	closedir(d);
	for (auto &fs : all) {
		Bench *B = new Bench; std::string f = std::string(dir) + "/" + fs.first + ".a"; FILE *i = fopen(f.c_str(), "rb"); NEED(i); fseek(i, 0, SEEK_END); size_t len = ftell(i); rewind(i);
		B->up(((len + (1 << 19) - 1) >> 19 << 19 >> 20) + 1); NEED(fread(B->at(0), 1, len, i) == len); fclose(i);
		uint64_t t = now; B->take(); printf("%s: %u blocks, %.0f ms at 20 MB/s, nothing counted as used by macOS\n", fs.first.c_str(), B->w.blocks(), (now - t) / 1000.0); NEED(!B->changed());
		std::sort(fs.second.begin(), fs.second.end());
		for (auto &x : fs.second) {
			B->h.over.clear(); FILE *g = fopen((std::string(dir) + "/" + x).c_str(), "rb"); NEED(g); uint32_t b; Bytes v(512); while (fread(&b, 4, 1, g) == 1) { NEED(fread(v.data(), 512, 1, g) == 1); B->h.over[b] = v; } fclose(g);
			size_t blocks = B->h.over.size(); std::map<uint32_t, Bytes> o; o.swap(B->h.over); B->take(); o.swap(B->h.over); bool c = B->changed();
			n++; missed += !c && blocks; printf("  %-6s %-28s %5zu blocks changed\n", c ? "seen" : blocks ? "MISSED" : "-", x.c_str(), blocks);
		}
		delete B;
	}
	printf("%d changes, %d missed\n", n, missed);
	return 0;
}
int main(int c, char **v) { return c == 3 ? pairs(v[2]) : desk(); }
