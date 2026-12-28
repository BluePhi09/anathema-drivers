#!/usr/bin/env python3
"""names.py KEXT...: ends with 1 when a kext needs a name that nothing gives it. A part that is compiled but left out of the link list
builds without a word, and the kext then fails to load in macOS.

What counts: the kernel and the kexts of Apple's Kernel Debug Kit that the kext's Info.plist names (OSBundleLibraries), and our own ones, built
beside it. KDK: the kit's root (the folder with System/Library in it); else the newest one under ${WORK:-~/m27}/kdk."""
import glob, os, plistlib, re, subprocess, sys
from pathlib import Path


# a spare place in a class's table that a later macOS uses for a real function: the kext linker puts that one in, the old name is not looked up
SPARE = re.compile(r"__ZN\d+(\w+?)\d+_RESERVED\1\d+Ev")

# names a kext takes from another one without naming it in OSBundleLibraries: the collection linker looks through every kext in the collection
ELSEWHERE = {"net.summyt.anathema.radeon": {"_AcpiGetTable"}}  # AnathemaACPIPlatform has it (ACPICA)


def nm(f, *a): return {l.split()[-1] for l in subprocess.run(["llvm-nm", *a, "-arch", "x86_64", f], capture_output=True, text=True, check=True).stdout.splitlines() if l.strip() and not l.endswith(":")}
def info(k): return plistlib.loads(next(p for p in (Path(k) / "Contents/Info.plist", Path(k) / "Info.plist") if p.exists()).read_bytes())
def program(k, i): return next((p for p in (Path(k) / "Contents/MacOS" / i.get("CFBundleExecutable", "-"), Path(k) / i.get("CFBundleExecutable", "-")) if p.is_file()), None)


def kit():
    c = [os.environ["KDK"]] if os.environ.get("KDK") else sorted(glob.glob(os.path.expanduser(os.environ.get("WORK") or "~/m27") + "/kdk/*"), reverse=True)
    return next((Path(x) for x in c if (Path(x) / "System/Library/Kernels/kernel").is_file()), None)


def main(kexts):
    root = kit()
    if not root: print("names.py: NAMES NOT CHECKED, no Kernel Debug Kit: set KDK to its folder (with System/Library in it)", file=sys.stderr); return 0
    kernel, where, bad = nm(root / "System/Library/Kernels/kernel", "-g", "--defined-only"), {}, 0
    if len(kernel) < 10000: print(f"names.py: only {len(kernel)} names in the kit's kernel", file=sys.stderr); return 1
    for k in [k for d in ("*.kext", "*.kext/Contents/PlugIns/*.kext", "*.kext/PlugIns/*.kext") for k in glob.glob(str(root / "System/Library/Extensions" / d))]:
        try: i = info(k); where.setdefault(i["CFBundleIdentifier"], program(k, i))
        except (StopIteration, KeyError, plistlib.InvalidFileException): pass
    for k in kexts:
        i = info(k); f = program(k, i)
        if not f:
            if i.get("CFBundleExecutable"): print(f"{k}: no program in it", file=sys.stderr); bad += 1
            continue
        for o in glob.glob(str(Path(k).resolve().parent.parent / "*/*.kext")):
            try: j = info(o); where.setdefault(j["CFBundleIdentifier"], program(o, j))
            except (StopIteration, KeyError): pass
        have, missing = set(kernel), []
        for lib in i.get("OSBundleLibraries", {}):
            if lib.startswith("com.apple.kpi."): continue
            if where.get(lib): have |= nm(where[lib], "-g", "--defined-only")
            else: missing.append(lib)
        need = nm(f, "-u"); lost = sorted(x for x in need - have - ELSEWHERE.get(i.get("CFBundleIdentifier"), set()) if not SPARE.fullmatch(x))
        if not need: print(f"{k}: no names needed at all? not checked", file=sys.stderr); bad += 1
        if lost:
            bad += 1; print(f"{k}: {len(lost)} names that neither the kernel nor its OSBundleLibraries have" + (f" (not found: {', '.join(missing)})" if missing else ""), file=sys.stderr)
            print(*("   " + x for x in lost[:40]), sep="\n", file=sys.stderr)
        else: print(f"{Path(k).name}: all {len(need)} names found")
    return 1 if bad else 0


if __name__ == "__main__": sys.exit(main(sys.argv[1:]) if sys.argv[1:] else __doc__)
