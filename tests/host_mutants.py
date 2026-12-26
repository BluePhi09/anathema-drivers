#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Take the cures for a dead, frozen or stuck chip out of a driver one by one: its host test (tests/run.sh) must fail each time.
usage: host_mutants.py [DRIVER...]"""
import os, shutil, subprocess, sys, tempfile
from pathlib import Path
K = Path(__file__).resolve().parent.parent
M = {
    "RGE": [
        ("rge.cpp", "return (rge_dead(sc) || !anaInTime(&sc->sc_card) ? 1 : 20000);", "return (20000);"),
        ("rge.cpp", "status != 0xffff && ", ""),
        ("rge.cpp", "	if (anaFailed(&sc->sc_card))\n		rge_init(sc);\n	else\n		rge_stop(sc);", "	rge_init(sc);"),
        ("rge.cpp", "++sc->sc_idleintrs > RGE_IDLE_INTRS", "0"),
        ("rge.cpp", "	if (sc->sc_idleintrs > RGE_IDLE_INTRS && sc->sc_running)", "	if (0)"),
        ("rge.cpp", "	else if (rge_init(sc) == 0)\n		return (2);", ""),
        ("rge.cpp", "	} else if (!anaAgain(&sc->sc_card))", "	} else if (0)"),
        ("rge.cpp", "	if (rge_phy_config(sc) || rge_dead(sc) || !anaInTime(&sc->sc_card))", "	if (rge_phy_config(sc) && 0)"),
    ],
    "RE": [
        ("re.cpp", "rval == 0xff ? 0 : rval", "rval"),
        ("re.cpp", "sc->sc_waitfails >= RE_DEAD_WAITS", "0"),
        ("re.cpp", " ||\n\t    !anaInTime(&sc->sc_card))\n\t\treturn (-1);", ")\n\t\treturn (-1);"),
        ("re.cpp", "	if (anaFailed(&sc->sc_card))\n		re_init(sc);\n	else\n		re_stop(sc);", "	re_init(sc);"),
        ("re.cpp", " && sc->sc_waitfails < RE_DEAD_WAITS", ""),
        ("re.cpp", "	if (sc->sc_waitfails == sc->sc_waitseen)\n		sc->sc_waitfails = 0;\n", ""),
        ("re.cpp", "++sc->sc_idleintrs > RE_IDLE_INTRS", "0"),
        ("re.cpp", "	if (sc->sc_idleintrs > RE_IDLE_INTRS && sc->sc_running)", "	if (0)"),
        ("re.cpp", "	else if (re_init(sc) == 0)\n		return (2);", ""),
        ("re.cpp", "	} else if (!anaAgain(&sc->sc_card))", "	} else if (0)"),
    ],
}
missed = 0
for d in sys.argv[1:] or M:
    for f, old, new in M[d]:
        with tempfile.TemporaryDirectory(dir=os.getenv("TMPDIR")) as t:
            t = Path(t); shutil.copytree(K / f"Anathema{d}", t / f"Anathema{d}"); shutil.copytree(K / "shared", t / "shared")
            if d != "RGE": shutil.copytree(K / "AnathemaRGE/tests/stub", t / "AnathemaRGE/tests/stub")
            p = t / f"Anathema{d}" / f; s = p.read_text()
            if old not in s: sys.exit(f"{d}: {f}: nothing to change: {old}")
            p.write_text(s.replace(old, new))
            r = subprocess.run(["timeout", "-k", "5", "600", "bash", t / f"Anathema{d}/tests/run.sh"], capture_output=True, text=True)
            if r.returncode in (124, 137): print("caught (never ends)", d, repr(old[:60]), flush=True); continue
            why = next((l for l in (r.stdout + r.stderr).splitlines() if "FAIL" in l or "error:" in l or "ERROR" in l), "")
            if "error:" in r.stderr and "Sanitizer" not in r.stderr: sys.exit(f"{d}: does not compile, proves nothing: {why}")
            missed += r.returncode == 0; print("caught" if r.returncode else "MISSED", d, repr(old[:60]), why[:120], flush=True)
sys.exit(missed != 0)
