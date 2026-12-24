#!/usr/bin/env python3
"""Takes every guard of the handler out, one at a time, and expects a test to fail: a guard no test misses is not tested.
mutate.py [NAME...]     needs clang on x86_64 Linux, about a minute. run.sh calls it."""
import os, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SAN = ["-g", "-O1", "-w", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
PARTS = ["../decode.c", "../step.c", "../image.c", "../run.S"]
TRAP = (["-DSA_HOST", "-mno-mmx", *SAN, "trap_test.c", *PARTS], [])
CPU = (["-O1", "-w", "-mno-mmx", "-mno-sse", "-no-pie", "-fno-pie", "cpu_test.c", *PARTS], ["1"])
FUZZ = (["-DSTANDALONE", *SAN, "fuzz.c", *PARTS], ["3000000"])

# name, file, the guard, without it, the test that must notice
GUARDS = [
    ("64-bit state only", "trap.c", "s->flavor != SAVED_STATE64 || ", "", TRAP),
    ("trap 13 only", "trap.c", "s->trapno != T_GENERAL_PROTECTION || ", "", TRAP),
    ("64-bit user code only", "trap.c", " || s->cs != USER64_CS_", "", TRAP),
    ("error code 0 only", "trap.c", " || s->err)", ")", TRAP),
    ("off means off", "trap.c", "if (!enabled) return 0;\n\t\tPE_parse", "PE_parse", TRAP),
    ("off by boot-arg at the first fault", "trap.c", "if (!enabled) return 0;\n\t}", "}", TRAP),
    ("setting: unknown values mean 1", "trap.c", "\tenabled = v == OFF || v == NOT_STACK ? v : ALL;\n\tsysctl", "\tenabled = v;\n\tsysctl", TRAP),
    ("sysctl for root only", "trap.c", "CTLFLAG_RW | CTLFLAG_LOCKED", "CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED", TRAP),
    ("interrupts on for the copies", "trap.c", "ml_set_interrupts_enabled(TRUE);", ";", TRAP),
    ("interrupts off for user_trap", "trap.c", "ml_set_interrupts_enabled(FALSE);", ";", TRAP),
    ("a debugger's state stays", "trap.c", "if (ok && s->rip == rip)", "if (ok)", TRAP),
    ("single step", "trap.c", "if (!(r.rflags & RFLAGS_TF)) return 1;", "return 1;", TRAP),
    ("log limit", "trap.c", "l->quiet++;\n\t\treturn 0;", "l->quiet++;", TRAP),
    ("log limit: 32 at once", "trap.c", "l->lines >= 32", "l->lines >= 3200", TRAP),
    ("log limit for stack lines", "trap.c", "if (places[slot] == place || !may_log(&l)) return;", "if (places[slot] == place) return;", TRAP),
    ("printable names", "trap.c", "if (*name < ' ' || *name > 126) *name = '?';", ";", TRAP),
    ("stack: rsp-based", "trap.c", "if (in->base == SA_RSP) return 1;", "if (in->base == SA_RSP) return 0;", TRAP),
    ("stack: no lookup far away", "trap.c", "if (in->ea - rsp + (64ull << 20) >= 128ull << 20) return 0;", "", TRAP),
    ("stack: the region", "trap.c", "return at <= rsp && in->ea >= at && in->ea - at < size;", "return 0;", TRAP),
    ("stack: left alone with 2", "trap.c", "return !left;", "return 1;", TRAP),
    ("one read of the code", "step.c", "if (sa_decode(code,", "if (sa_copyin(r->rip, code, 4) || sa_decode(code,", TRAP),
    ("code that can't be read", "step.c", "if (n >= sizeof code || sa_copyin(r->rip, code, n)) return 0;", "sa_copyin(r->rip, code, n);", TRAP),
    ("code up to the page's end", "step.c", "if (n >= sizeof code || sa_copyin(r->rip, code, n)) return 0;", "return 0;", TRAP),
    ("misaligned operands only", "step.c", " || !(in.ea & 15)", "", TRAP),
    ("the wish of trap.c", "step.c", " || !sa_wanted(r, &in)", "", TRAP),
    ("a load that fails", "step.c", "if (sa_copyin(in.ea, m, 16)) return 0;", "sa_copyin(in.ea, m, 16);", TRAP),
    ("a store that fails", "step.c", "if (sa_copyout(d, in.ea, 16)) return 0;", "sa_copyout(d, in.ea, 16);", TRAP),
    ("unmasked underflow", "step.c", "if ((in.flags & SA_FP) && !(mx & MX_UM)) return 0;", "", TRAP),
    ("exceptions masked in the stub", "step.c", "now = (mx | MX_MASKS)", "now = (mx | 0)", TRAP),
    ("unmasked exceptions are the program's", "step.c", "if (now & ~(mx >> 7)) return 0;", "", TRAP),
    ("RF cleared", "step.c", "r->rflags &= ~(uint64_t)FL_RF;", "", TRAP),
    ("only the arithmetic flags", "step.c", "(r->rflags & ~all) | (fl & all)", "fl", TRAP),
    ("processor features", "decode.c", "if (!num || !(ops[num - 1].feat & features)) return -1;", "if (!num) return -1;", TRAP),
    ("known opcodes only", "decode.c", "if (!num || !(", "if (!(", FUZZ),
    ("register operands", "decode.c", "if (mod == 3) return -1;", "", TRAP),
    ("15 bytes at most", "decode.c", "if (n > 15) n = 15;", "", TRAP),
    ("code cut off before the opcode", "decode.c", "if (n - i < 3 || code[i] != 0x0f)", "if (code[i] != 0x0f)", TRAP),
    ("code cut off before modrm", "decode.c", "if (n - i < 2) return -1;", "", TRAP),
    ("code cut off before sib", "decode.c", "if (i >= n) return -1;", "", TRAP),
    ("code cut off before the displacement", "decode.c", "if (n - i < disp + !!(flags & SA_IMM)) return -1;", "", TRAP),
    ("two mandatory prefixes", "decode.c", "if (rep && p66) return -1;", "", FUZZ),
    # noticed on every processor, also on one without the instruction
    ("table: gf2p8mulb", "insns.def", "S66(0xcf, GFNI) ", "", CPU),
    ("table: gf2p8affineqb", "insns.def", "A66(0xce, GFNI, IMM) ", "", CPU),
    ("table: gf2p8affineinvqb's immediate", "insns.def", "A66(0xcf, GFNI, IMM)", "A66(0xcf, GFNI, 0)", CPU),
    ("table: gf2p8mulb's feature", "insns.def", "S66(0xcf, GFNI)", "S66(0xcf, SSE2)", CPU),
    ("table: sha1rnds4", "insns.def", "OP(NP, 3, 0xcc, SHA, IMM)", "", CPU),
    ("table: nothing undocumented", "insns.def", "S66(0xcf, GFNI)", "S66(0xcf, GFNI) S66(0xce, GFNI)", CPU),
    ("image list: entries", "image.c", "if (count > MAX_IMAGES) count = MAX_IMAGES;", "", TRAP),
    ("image list: name's length", "image.c", "at < sizeof out->name - 1", "1", TRAP),
    ("image list: name's characters", "image.c", "c > ' ' && c < 127 ? c : '?'", "c", TRAP),
    ("image list: unreadable", "image.c", "n * (unsigned)sizeof *e)) return -1;", "n * (unsigned)sizeof *e)) continue;", TRAP),
]

def one(guard, top):
    name, file, old, new, (build, args) = guard
    d = os.path.join(top, "".join(c if c.isalnum() else "-" for c in name))
    shutil.copytree(HERE, d)
    path = os.path.join(d, file)
    text = open(path).read()
    if text.count(old) != 1:
        return name, f"the guard is {text.count(old)} times in {file}, not once"
    open(path, "w").write(text.replace(old, new))
    t = os.path.join(d, "tests")
    b = subprocess.run([os.environ.get("CC", "clang"), *build, "-o", "t"], cwd=t, capture_output=True, text=True)
    if b.returncode:
        return name, "does not build: " + b.stderr[:300]
    try:
        r = subprocess.run(["./t", *args], cwd=t, capture_output=True, text=True, timeout=300, errors="replace")
    except subprocess.TimeoutExpired:
        return name, None
    return name, None if r.returncode else "NO TEST FAILS without it"

def main():
    chosen = [g for g in GUARDS if not sys.argv[1:] or g[0] in sys.argv[1:]]
    with tempfile.TemporaryDirectory() as top, ThreadPoolExecutor(int(os.environ.get("JOBS", "3"))) as pool:
        results = list(pool.map(lambda g: one(g, top), chosen))
    bad = [(n, why) for n, why in results if why]
    for n, why in bad:
        print(f"FAILED: {n}: {why}")
    print(f"{len(results) - len(bad)} of {len(results)} guards: a test fails without them")
    return bool(bad) or not results

sys.exit(main())
