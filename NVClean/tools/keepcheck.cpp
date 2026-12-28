// keepcheck.cpp: host check of src/kext/keep.h (build.sh runs it). SPDX-License-Identifier: MIT
#include "../src/kext/keep.h"
#include <stdio.h>
#include <stdlib.h>
#include <string>
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "keepcheck: FAILED %s (line %d)\n", #c, __LINE__); fails++; } } while (0)
static Keep *k;
static std::string text()
{
    const char head[] = "head";
    char *b = (char *)malloc(Keep::kText);              // exactly the size keep.cpp has: the sanitizer sees a byte too many
    const unsigned n = k->text(b, Keep::kText, head);
    std::string s(b);
    CHECK(s.size() == n);
    free(b);
    return s;
}
static bool has(const std::string &s, const char *p) { return s.find(p) != std::string::npos; }
static std::string masked(const char *s) { char b[512]; snprintf(b, sizeof(b), "%s", s); keep_private(b); return b; }
int main()
{
    k = (Keep *)calloc(1, sizeof(Keep));
    CHECK(text() == "head");
    k->add("0.001 ", "one");
    k->add("0.002 ", "two | three\nfour\x01\xc3");
    CHECK(text() == "head|0.001 one|0.002 two / three four??");
    // a flood of every length: the first lines stay, the newest are there whole, the count of the others is right
    for (unsigned i = 0; i < 20000; i++) {
        char l[1200];
        unsigned n = (unsigned)snprintf(l, sizeof(l), "line %u end%s", i, i == 19999 ? "" : " ");
        if (i != 19999) for (unsigned pad = i * 7 % 900; pad; pad--) l[n++] = 'p';
        l[n] = 0;
        k->add("1.000 ", l);
        if (i % 97 && i < 19990) continue;
        const std::string s = text();
        CHECK(s.compare(0, 14, "head|0.001 one") == 0 && has(s, "|1.000 line 0 end"));
        char now[40]; snprintf(now, sizeof(now), "|1.000 line %u end", i);
        CHECK(has(s, now));
        unsigned whole = 0, gone = 0;
        size_t at = 0;
        while (at < s.size()) {
            size_t e = s.find('|', at);
            if (e == std::string::npos) e = s.size();
            const std::string one = s.substr(at, e - at);
            if (!one.compare(0, 4, "... ")) gone = (unsigned)atoi(one.c_str() + 4);
            else if (at) { whole++; CHECK(one[1] == '.' && one[5] == ' '); }
            at = e + 1;
        }
        CHECK(whole + gone == i + 3);
    }
    CHECK(has(text(), " lines not kept ...|"));
    // what names one card or one monitor
    CHECK(masked("Allocated GPU:0 (GPU-0123abcd-89ab-cdef-0123-456789abcdef) @ PCI") == "Allocated GPU:0 (GPU-xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx) @ PCI");
    CHECK(masked("GPU-0123abcd-89ab") == "GPU-xxxxxxxxxxxxx");
    CHECK(masked("GPU-side and GPU-").compare("GPU-side and GPU-") == 0);
    CHECK(masked("  Serial Number              : 0x1a2b\nnext: 5") == "  Serial Number              : xxxxxx\nnext: 5");
    CHECK(masked("Serial Number String         : AB 12") == "Serial Number String         : xx xx");
    CHECK(masked("Serial Number") == "Serial Number");
    free(k);
    if (!fails) puts("keepcheck: ok");
    return fails != 0;
}
