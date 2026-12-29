// keep.h: the driver's own log lines, kept for as long as the system runs: the first ones for good, then the newest. The kernel's log is
// one ring for everybody, and other parts of the system push our lines out of it within minutes. No IOKit here: tools/keepcheck.cpp
// tests it. SPDX-License-Identifier: MIT
#ifndef NVCLEAN_KEEP_H
#define NVCLEAN_KEEP_H
#include <stdint.h>
#include <string.h>

// What names one card or one monitor is taken out, in place: the text goes into reports that people pass on.
static inline bool keep_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static inline void keep_private(char *s)
{
    for (char *p = s; *p; p++) {
        if (*p == 'G' && !strncmp(p, "GPU-", 4)) {                       // GPU-xxxxxxxx-xxxx-...: the card's UUID; "GPU-side" stays
            unsigned n = 0;
            while (keep_hex(p[4 + n])) n++;
            if (n == 8 && p[12] == '-') for (p += 4; keep_hex(*p) || *p == '-'; p++) *p = 'x';
            if (!*p) return;
        } else if (*p == 'e' && !strncmp(p, "erial Number", 12)) {       // a monitor's: the value goes, up to the end of the line
            for (p += 12; *p && *p != ':' && *p != '\n'; p++) { }
            if (*p == ':') for (p++; *p && *p != '\n'; p++) if (*p != ' ') *p = 'x';
            if (!*p) return;
        }
    }
}

struct Keep {
    static const unsigned kFirst = 10240, kLast = 14336, kLine = 400;
    static const unsigned kText = kFirst + kLast + 256;     // what text() may need
    char first[kFirst], last[kLast];
    unsigned nFirst;            // bytes in first
    bool firstOver;             // a line did not fit: everything from there on goes into last
    uint64_t nLast;             // bytes ever put into last
    unsigned lines, linesFirst;

    // One line, as "12.345 text"; what a property can't show well is replaced, so '|' only ever ends a line. Bounded, no allocation.
    void add(const char *stamp, const char *l)
    {
        char b[kLine + 1];
        unsigned n = 0;
        for (const char *p = stamp; *p && n < kLine - 1; p++) b[n++] = *p;
        for (const char *p = l; *p && n < kLine - 1; p++) {
            const char c = *p;
            b[n++] = c == '|' ? '/' : c == '\n' || c == '\t' ? ' ' : c < 0x20 || c > 0x7e ? '?' : c;
        }
        b[n++] = '|';
        lines++;
        if (!firstOver && n <= kFirst - nFirst) {
            memcpy(first + nFirst, b, n);
            nFirst += n;
            linesFirst++;
            return;
        }
        firstOver = true;
        for (unsigned i = 0; i < n; i++) last[nLast++ % kLast] = b[i];
    }

    // Everything kept, ended by 0, without the last '|'; cap >= kText + the length of head. Returns the length.
    unsigned text(char *out, unsigned cap, const char *head) const
    {
        unsigned n = 0;
        const auto put = [&](const char *s, unsigned len) { for (unsigned i = 0; i < len && n + 1 < cap; i++) out[n++] = s[i]; };
        const auto number = [&](unsigned v) { char d[12]; unsigned k = sizeof(d); do d[--k] = (char)('0' + v % 10); while (v /= 10); put(d + k, sizeof(d) - k); };
        put(head, (unsigned)strlen(head));
        put("|", 1);
        put(first, nFirst);
        uint64_t from = nLast > kLast ? nLast - kLast : 0;
        // the oldest line there has lost its beginning, unless the byte before it ended a line, which nobody knows any more
        if (from) { while (from < nLast && last[from % kLast] != '|') from++; from++; }
        unsigned have = linesFirst;
        for (uint64_t i = from; i < nLast; i++) have += last[i % kLast] == '|';
        if (have < lines) { put("... ", 4); number(lines - have); put(" lines not kept ...|", 20); }
        for (uint64_t i = from; i < nLast; i++) put(&last[i % kLast], 1);
        if (n && out[n - 1] == '|') n--;
        out[n] = 0;
        return n;
    }
};
#endif
