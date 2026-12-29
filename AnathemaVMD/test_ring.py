#!/usr/bin/env python3
"""test_ring.py [WORK]: tests of vmd_ring.h (test_order.cpp: every order of two processors; test_ring.cpp: real ones), then each safeguard taken out once: the tests must fail then."""
import os, shutil, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
work = sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp()
os.makedirs(work, exist_ok=True)
good = open(here + "/vmd_ring.h").read()
for name in ("test_ring.cpp", "test_order.cpp"): open(work + "/" + name, "w").write(open(here + "/" + name).read())

# directly in front of every program: a nice further out can be undone
LOW = ["nice", "-n", "39"] + (["chrt", "-b", "0"] if shutil.which("chrt") else [])

def run(text):
    open(work + "/vmd_ring.h", "w").write(text)
    for name in ("order", "ring"):
        subprocess.run(LOW + ["c++", "-std=gnu++17", "-O2", "-pthread", "test_%s.cpp" % name, "-o", name], cwd=work, check=True)
        try: r = subprocess.run(LOW + ["./" + name], cwd=work, capture_output=True, text=True, timeout=100)
        except subprocess.TimeoutExpired: return False, name + ": stands still"
        said = name + ": " + (r.stdout.strip().splitlines() or ["rc %d" % r.returncode])[-1][:150]
        if r.returncode: return False, said
    return True, said

ok, said = run(good)
if not ok: sys.exit("FAILED: " + said)
MISTAKES = [
    ("v->interruptActive = 1;\n\tvmdFence();", "v->interruptActive = 1;"),
    ("if (h) h(", "h("),
    ("bool off = v->interruptDisabledSoft || v->interruptDisabledHard;", "bool off = v->interruptDisabledHard;"),
    ("bool off = v->interruptDisabledSoft || v->interruptDisabledHard;", "bool off = v->interruptDisabledSoft;"),
    ("\t\t\toff = v->interruptDisabledSoft || v->interruptDisabledHard;     /* still? */\n", ""),
    ("__atomic_compare_exchange_n(&v->interruptRegistered, &one, (char)3, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);", "(void)one; v->interruptRegistered = 3;"),
    ("\t\t\t\tv->interruptDisabledHard = 1;\n", ""),
    ("\t\t\tlock.take();\n", ""), ("\tlock.take();\n\tconst", "\tconst"),
    ("\t\t\tlock.drop();\n", ""), ("\tlock.drop();\n\treturn", "\treturn"),
    ("\tvmdFence();\n\twhile (v->interruptActive) __builtin_ia32_pause();", ""),
    ("due = !v->interruptDisabledSoft &&", "due ="),
    ("due) v->interruptDisabledHard = 0;", "due) {}"),
    ("(v->interruptDisabledHard || v->interruptRegistered == 3)", "v->interruptDisabledHard"),
    ("(v->interruptDisabledHard || v->interruptRegistered == 3)", "v->interruptRegistered == 3"),
    ("__atomic_exchange_n(&v->handler, nothing, __ATOMIC_SEQ_CST);", "__atomic_load_n(&v->handler, __ATOMIC_SEQ_CST);"),
    ("if (t & 1) while", "if (0) while"),
    ("void gone(unsigned own) {\n\t\tvmdFence();\n", "void gone(unsigned own) {\n"),
]
missed = 0
for old, new in MISTAKES:
    assert good.count(old) == 1, old
    # some of them show only when two processors are at it in the same nanoseconds, which a machine full of other work doesn't always give
    for _ in range(8):
        ok, said = run(good.replace(old, new))
        if not ok: break
    if ok: missed += 1
    print("%s %-60r %s" % ("NOT CAUGHT" if ok else "caught    ", old[:58], said))
sys.exit("%d not caught" % missed if missed else print("ok, %d mistakes caught" % len(MISTAKES)))
