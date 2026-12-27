#!/usr/bin/env python3
"""test_leave.py: AnathemaVMD.cpp itself on a made-up IOKit (test_leave.cpp), then with each safeguard of the leaving taken out once: the test must fail then."""
import os, re, shutil, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
HEADERS = "IOLib IOService IOMapper IOPlatformExpert IODeviceTreeSupport pci/IOPCIDevice pci/IOPCIBridge".split()
LOW = ["nice", "-n", "39"] + (["chrt", "-b", "0"] if shutil.which("chrt") else [])

def run(driver, ring, work):
    for h in HEADERS: os.makedirs(os.path.dirname(f"{work}/IOKit/{h}"), exist_ok=True); open(f"{work}/IOKit/{h}.h", "w").close()
    driver = driver.replace('#include "pcifamily.h"\n', "").replace("../shared/anx_off.h", here + "/../shared/anx_off.h").replace("../shared/pci_d3.h", here + "/../shared/pci_d3.h")
    open(work + "/driver.inc", "w").write("static bool anxOff(const char *) { return false; }\n" + driver); open(work + "/vmd_ring.h", "w").write(ring)
    shutil.copy(here + "/vmd_chip.h", work); shutil.copy(here + "/test_leave.cpp", work)
    text = open(work + "/test_leave.cpp").read().replace("../shared/test_iokit.h", here + "/../shared/test_iokit.h"); open(work + "/test_leave.cpp", "w").write(text)
    subprocess.run(LOW + ["clang++", "-std=gnu++17", "-g", "-O1", "-w", "-pthread", "-fsanitize=address", "-I.", "test_leave.cpp", "-o", "t"], cwd=work, check=True)
    try: r = subprocess.run(LOW + ["./t"], cwd=work, capture_output=True, text=True, timeout=60, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})
    except subprocess.TimeoutExpired: return False, "stands still"
    said = (re.findall(r"^.*FAILED.*$|^SUMMARY.*$", r.stdout + r.stderr, re.M) or r.stdout.strip().splitlines() or ["?"])[0]
    return r.returncode == 0, re.sub(r"\s+", " ", said)[:120]

MISTAKES = [        # "": in vmd_ring.h
    ("	if (interrupts) interrupts->leave(); ", "	"),                      # 1.0.6
    ("	getPlatform()->deregisterInterruptController(const_cast<OSSymbol *>(name));\n", ""),
    ("(name));\n	terminate();\n", "(name));\n"),
    ("	if (left) return;\n", ""),
    ("inside.gone(own);\n	getPlatform", ";\n	getPlatform"),
    ("	retain();\n	IOReturn e", "	IOReturn e"),
    ("	if (e != kIOReturnSuccess) release();\n", ""),
    ("	if (held) release();", "	if (0) release();"),
    ("	if (held) release();", "	release();"),
    ("return was && was != nothing;", "return true;"),
    ("	IOReturn setPowerState(unsigned long, IOService *) override;\n	/* No line interrupts behind a VMD: don't let the question reach the PC's own tables. */\n	IOReturn callPlatformFunction(const OSSymbol *f, bool wait, void *a, void *b, void *c, void *d) override {\n		if (",
     "	IOReturn setPowerState(unsigned long, IOService *) override;\n	IOReturn callPlatformFunction(const OSSymbol *f, bool wait, void *a, void *b, void *c, void *d) override {\n		if (0 && "),
    ("		nub->retain(); ", "		"),
    ("	nub = OSTypeAlloc(IOService);", "	struct Ours : IOService {}; nub = OSTypeAlloc(Ours);"),
    ("if (!b->probe(nub, &score) || !b->start(nub)) b->detach(nub);", "if (b->probe(nub, &score)) b->start(nub);"),
    ("if (!b->probe(nub, &score) || !b->start(nub))", "if (!b->start(nub))"),
    ("	OSSafeReleaseNULL(b);\n", ""),
    ("	if (opened && provider == pci) {", "	undo(); if (opened && provider == pci) {"),
    ("		if (asleep) return nullptr; ", "		"),
    ("{ if (!returned()) return kIOPMAckImplied; asleep = false; }", "asleep = false;"),
    ("if (!returned()) return kIOPMAckImplied;", "returned();"),
    ("			pci->restoreDeviceState();\n		} else if", "		} else if"),
    ("i < 250;", "i < 10;"),
    ("		if (state >= 0 && !(state & kPCIPMCSPowerStateMask)) {\n", "		if (pm) pci->configWrite16(pm + 4, kPCIPMCSPowerStateD0);\n		if (true) {\n"),
    (" && !gone)", ")"),
    ("		if (placed()) asleep = true;\n		else {", "		asleep = true; if (0) {"),
    ("d3 = false; pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);", "d3 = false;"),
    ("running && keep &&", "running && d3 &&"),
    ("if (!--tries) return false;", "return false;"),
]
if __name__ == "__main__":
    good = {f: open(f"{here}/{f}").read() for f in ("AnathemaVMD.cpp", "vmd_ring.h")}; missed = 0
    with tempfile.TemporaryDirectory() as work:
        ok, said = run(*good.values(), work); print(said)
        if not ok: sys.exit("FAILED: " + said)
        for old, new in MISTAKES:
            f = [k for k in good if good[k].count(old) == 1]; assert len(f) == 1, old
            ok, said = run(*{**good, f[0]: good[f[0]].replace(old, new)}.values(), work); missed += ok
            print("%s %-55r %s" % ("NOT CAUGHT" if ok else "caught    ", old.strip()[:52], said))
    sys.exit("%d not caught" % missed if missed else print("ok, %d mistakes caught" % len(MISTAKES)))
