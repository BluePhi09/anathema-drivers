// parse_files FILE...: runs batches written by a program (raw dwords, name PID-NUMBER-GPUADDRESS.bin) through the parser and lists those it
// refuses. build: c++ -O2 parse_files.cpp ../hgt_parse.cpp. SPDX-License-Identifier: MIT
#include "../hgt_parse.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
static std::vector<uint32_t> file, prog(HP_PROG_MAX), page(1024), copy_(HP_COPY_MAX + HP_CHUNK);
static uint32_t base;
int main(int n, char **v)
{
	uint64_t good = 0, dwords = 0, loads = 0; std::map<std::string, std::pair<int, std::string>> why;
	for (int i = 1; i < n; i++) {
		FILE *f = fopen(v[i], "rb"); if (!f) continue;
		fseek(f, 0, SEEK_END); long len = ftell(f); rewind(f); file.assign(len / 4, 0); if (fread(file.data(), 4, len / 4, f)) {} fclose(f);
		const char *a = strrchr(v[i], '-'); base = (uint32_t)strtoul(a ? a + 1 : "0", nullptr, 16);
		HgtParse p{};
		p.fetch = [](void *, uint32_t va, uint32_t *to) { memset(to, 0, 4096); bool any = false; for (uint32_t k = 0; k < 1024; k++) { uint32_t w = (va + k * 4 - base) / 4; if (va + k * 4 >= base && w < file.size()) { to[k] = file[w]; any = true; } } return any; };
		p.chunk = [](void *, uint32_t c) { return (c + 1) * (size_t)HP_CHUNK <= copy_.size() ? &copy_[c * (size_t)HP_CHUNK] : nullptr; };
		p.compute = true; p.limit = HP_COPY_MAX; p.base = 0x20000000; p.prog = prog.data(); p.page = page.data();
		hgtParseBegin(&p); int e = hgtParseBatch(&p, base, (uint32_t)len); if (!e) e = hgtParseEnd(&p);
		if (!e) { good++; dwords += p.at; loads += p.loads; continue; }
		char t[200]; snprintf(t, sizeof t, "%s (command %08x)", p.why ? p.why : "memory", p.badCmd);
		auto &w = why[t]; if (!w.first++) { snprintf(t, sizeof t, "%s at %x", v[i], p.badVa); w.second = t; }
	}
	printf("%lu accepted (%lu dwords, %lu register loads)\n", good, dwords, loads);
	for (auto &w : why) printf("%6d %s, first %s\n", w.second.first, w.first.c_str(), w.second.second.c_str());
	return !why.empty();
}
