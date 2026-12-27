#!/usr/bin/env python3
"""mutants.py [COUNT] [SEED] [JOBS]: one change in one line of the driver's core, then the host tests (-O2; they take 6 s, one that is still not done after LIMIT s hangs = caught): which changes does no test notice?
A mutant that does not compile is not counted. A survivor is a gap in the tests, or a line that makes no difference: look at each."""
import os, random, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
H = Path(__file__).resolve().parent; n, seed, jobs = (int(x) for x in (sys.argv[1:] + ["150", "1", "4"][len(sys.argv) - 1:])[:3])
OPS = [(r" == ", " != "), (r" != ", " == "), (r" < ", " <= "), (r" <= ", " < "), (r" > ", " >= "), (r" >= ", " > "), (r" && ", " || "), (r" \|\| ", " && "), (r"if \(!", "if ("), (r"if \((?!!)", "if (!"), (r" \+ ", " - "), (r" - ", " + "),
       (r" \| ", " & "), (r"& ~", "& "), (r"\bbreak;", ";"), (r"\bcontinue;", ";"), (r"\breturn false;", "return true;"), (r"\breturn true;", "return false;"), (r"\+\+", "--"), (r"^(\s*)[\w.>\[\]-]+ \|?&?=? ?[^=;]*;$", r"\1;"), (r"^(\s*)[\w.>-]+\([^;{]*\);$", r"\1;"),
       (r"\b(\d{2,5})\b", lambda m: str(int(m[1]) * 4))]
todo = []
for f in ("usb1.h", "usb1_dev.h", "handover.h"):
    for i, l in enumerate((H.parent / f).read_text().split("\n")):
        code = l.split("//")[0].rstrip()
        if not code.strip() or code.lstrip().startswith(("#", "struct", "*", "/*")) or "Log(" in code: continue
        for k, (a, b) in enumerate(OPS):
            for m in re.finditer(a, code):
                x = code[:m.start()] + (m.expand(b) if isinstance(b, str) else b(m)) + code[m.end():]
                if x != code: todo.append((f, i, k, x))
random.seed(seed); random.shuffle(todo); total = len(todo); todo = todo[:n]
W = ["-std=gnu++17", "-w"]
def one(t):
    f, i, k, x = t
    with tempfile.TemporaryDirectory(dir=os.environ.get("OUT")) as d:
        d = Path(d); shutil.copytree(H.parent, d / "k", ignore=shutil.ignore_patterns("*.kext", "build")); p = d / "k" / f; l = p.read_text().split("\n"); old = l[i]; l[i] = x; p.write_text("\n".join(l))
        for flags, name in ((["-O2"], "o2"),):
            if subprocess.run(["nice", "-n", "39", "clang++", *W, *flags, "test.cpp", "-o", str(d / name)], cwd=d / "k/tests", capture_output=True).returncode: return "nocompile", t, old
            try: r = subprocess.run(["nice", "-n", "39", str(d / name)], capture_output=True, timeout=int(os.environ.get("LIMIT", 90)), env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"), preexec_fn=lambda: __import__("resource").setrlimit(__import__("resource").RLIMIT_CORE, (0, 0))).returncode
            except subprocess.TimeoutExpired: return "hangs", t, old
            if r: return "caught", t, old
        return "SURVIVED", t, old
c = {}
with ThreadPoolExecutor(jobs) as e:
    for r, (f, i, k, x), old in e.map(one, todo):
        c[r] = c.get(r, 0) + 1
        if r == "SURVIVED": print(f"{r} {f}:{i + 1}\n  - {old.strip()[:150]}\n  + {x.strip()[:150]}", flush=True)
print(f"{len(todo)} of {total} possible: {c}")
