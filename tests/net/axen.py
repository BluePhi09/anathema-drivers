#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""axen.py [-v] [TREE]: AnathemaAXEN of a tree (default: this one) against the chip in axen.cpp. No QEMU, a few seconds."""
import os, pathlib, re, subprocess, sys, tempfile
HERE = pathlib.Path(__file__).resolve().parent
args = [a for a in sys.argv[1:] if a != "-v"]
tree = pathlib.Path(args[0]).resolve() if args else HERE.parent.parent
k = tree / "AnathemaAXEN"
with tempfile.TemporaryDirectory(dir=os.getenv("TMPDIR")) as t:
    t = pathlib.Path(t); inc = t / "inc"
    todo = [k / "AnathemaAXEN.cpp", *(tree / "shared").glob("*.h")]
    for h in {h for f in todo for h in re.findall(r"#\s*include <((?:IOKit|sys/kpi|mach|pexpert|net|libkern|kern)[^>]*)>", f.read_text())}:
        (inc / h).parent.mkdir(parents=True, exist_ok=True); (inc / h).write_text(f'#include "{HERE}/fakekit.h"\n')
    (t / "all.cpp").write_text(f'#include "{HERE}/axen.cpp"\n#include "{k}/AnathemaAXEN.cpp"\n')
    subprocess.run(["clang++", "-std=gnu++17", "-fpermissive", "-w", "-g", "-O1", "-fno-strict-aliasing", "-fsanitize=address,bounds",
                    f"-I{inc}", f"-I{HERE}", f"-I{k}", t / "all.cpp", "-o", t / "t"], check=True)
    sys.exit(subprocess.run([t / "t"] + ["-v"] * ("-v" in sys.argv), env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"}, timeout=300).returncode)
