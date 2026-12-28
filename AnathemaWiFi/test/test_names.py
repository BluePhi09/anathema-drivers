#!/usr/bin/env python3
"""rtw89's station code is compiled once more for every backend that uses it, under other names. A name missing in one *_names.h still links in the
kext: that backend then calls rtw89's function with its own card's data. So: whatever one backend renames, all of them rename, and nothing twice."""
import re, sys
from pathlib import Path
S = Path(__file__).resolve().parent.parent / "src"
names = {h.stem: dict(re.findall(r"^#define ((?:rtw|rtw89)_\w+)[ \t]+(\w+)", h.read_text(), re.M)) for h in sorted(S.glob("*/*_names.h"))}
own = set(re.findall(r"\b(rtw_sta_\w+)\(", re.sub(r"/\*.*?\*/", "", (S / "rtw89/rtw89_sta.h").read_text(), flags=re.S)))        # also a name that ALL forgot
if len(own) < 15: sys.exit(f"only {len(own)} functions found in rtw89_sta.h")
every = own.union(*names.values())
bad = [f"{h}: {n} is rtw89's own" for h, d in names.items() for n in sorted(every - set(d))]
seen = {}
for h, d in names.items():
    for n, to in d.items():
        if seen.setdefault(to, h) != h: bad.append(f"{h} and {seen[to]}: both have {to}")
# without this line the compiler does not ask whether these cards do protected management frames, and they would get rtw89's yes
for f in sorted(S.glob("*/*.cpp")):
    t = f.read_text()
    if "/Rtw89Backend.cpp\"" in t and not re.search(r"^#define RTW_OTHER_CARDS$", t, re.M): bad.append(f"{f.parent.name}/{f.name}: no #define RTW_OTHER_CARDS")
if len(names) < 3 or len(every) < 60: bad.append(f"only {len(names)} backends and {len(every)} names found")
print("\n".join(bad) or f"names: {len(every)} in each of {len(names)} backends, ok"); sys.exit(bool(bad))
