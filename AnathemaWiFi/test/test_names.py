#!/usr/bin/env python3
"""rtw89's station code is compiled once more for every backend that uses it, under other names. A name missing in one *_names.h still links in the
kext: that backend then calls rtw89's function with its own card's data. So: whatever one backend renames, all of them rename, and nothing twice."""
import re, sys
from pathlib import Path
S = Path(__file__).resolve().parent.parent / "src"
names = {h.stem: dict(re.findall(r"^#define ((?:rtw|rtw89)_\w+)[ \t]+(\w+)", h.read_text(), re.M)) for h in sorted(S.glob("*/*_names.h"))}
every = set().union(*names.values())
bad = [f"{h}: {n} is rtw89's own" for h, d in names.items() for n in sorted(every - set(d))]
seen = {}
for h, d in names.items():
    for n, to in d.items():
        if seen.setdefault(to, h) != h: bad.append(f"{h} and {seen[to]}: both have {to}")
if len(names) < 3 or len(every) < 60: bad.append(f"only {len(names)} backends and {len(every)} names found")
print("\n".join(bad) or f"names: {len(every)} in each of {len(names)} backends, ok"); sys.exit(bool(bad))
