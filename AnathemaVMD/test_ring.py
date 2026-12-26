#!/usr/bin/env python3
"""test_ring.py [WORK]: tests of vmd_ring.h, then each safeguard taken out once: the tests must fail then."""
import os, shutil, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp()
os.makedirs(work, exist_ok=True)
good = open(here + "/vmd_ring.h").read()
open(work + "/test_ring.cpp", "w").write(open(here + "/test_ring.cpp").read())

# directly in front of every program: a nice further out can be undone
LOW = ["nice", "-n", "39"] + (["chrt", "-b", "0"] if shutil.which("chrt") else [])

def run(text):
    open(work + "/vmd_ring.h", "w").write(text)
    subprocess.run(LOW + ["c++", "-std=c++17", "-O2", "-pthread", "test_ring.cpp", "-o", "ring"], cwd=work, check=True)
    try:
        r = subprocess.run(LOW + ["./ring"], cwd=work, capture_output=True, text=True, timeout=100)
    except subprocess.TimeoutExpired:
        return False, "stands still"
    return r.returncode == 0, (r.stdout.strip().splitlines() or ["rc %d" % r.returncode])[-1]

ok, said = run(good)
if not ok: sys.exit("FAILED: " + said)
MISTAKES = [
    ("v->interruptActive = 1;\n\tvmdFence();", "v->interruptActive = 1;"),
    ("if (h) h(", "h("),
    ("v->interruptDisabledSoft || v->interruptDisabledHard", "v->interruptDisabledHard"),
    ("__atomic_compare_exchange_n(&v->interruptRegistered, &one, (char)3, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);", "(void)one; v->interruptRegistered = 3;"),
    ("\tvmdFence();\n\twhile (v->interruptActive) __builtin_ia32_pause();", ""),
    ("bool vmdOn(V *v, bool wait) {\n", "bool vmdOn(V *v, bool wait) {\n\treturn false;\n"),
    ("bool wait) {\n\tvmdFence();", "bool wait) {"),
    (" && v->interruptRegistered != 3", ""),
    ("__atomic_store_n(&v->handler, nothing, __ATOMIC_SEQ_CST);", "(void)v; (void)nothing;"),
    ("if (t & 1) while", "if (0) while"),
    ("void gone(unsigned own) {\n\t\tvmdFence();\n", "void gone(unsigned own) {\n"),
]
missed = 0
for old, new in MISTAKES:
    assert good.count(old) == 1, old
    ok, said = run(good.replace(old, new))
    if ok: missed += 1
    print("%s %-60r %s" % ("NOT CAUGHT" if ok else "caught    ", old[:58], said))
sys.exit("%d not caught" % missed if missed else print("ok, %d mistakes caught" % len(MISTAKES)))
