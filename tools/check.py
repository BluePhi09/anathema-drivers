#!/usr/bin/env python3
"""Checks the driver folders: python3 tools/check.py [FOLDER WITH THE DRIVERS]

It reads files only and never runs anything from a driver's folder. Every fault is printed, and one is enough to fail."""
import json
import re
import sys
from pathlib import Path

LICENCES = {"BSD-2-Clause", "BSD-3-Clause", "BSD-4-Clause", "ISC", "MIT", "Zlib", "Apache-2.0"}
FIELDS = {"id", "name", "version", "maker", "about", "licence", "macos", "hardware"}
PATTERNS = {
    "id": r"[a-z0-9-]+(\.[a-z0-9-]+){2,}",
    "name": r"[^\x00-\x1f]{2,40}",
    "version": r"\d+(\.\d+){1,2}",
    "maker": r"[^\x00-\x1f]{1,40}",
    "about": r"[^\x00-\x1f]{10,200}",
    "macos": r"\d{2}[A-Z]\d{1,5}[a-z]?",
}
HARDWARE = r"(pci|usb):[0-9a-f]{4}:[0-9a-f]{4}|acpi:[A-Z0-9]{7,8}"
# the first bytes of finished programs and archives
BUILT = {
    b"\xcf\xfa\xed\xfe": "a built program", b"\xce\xfa\xed\xfe": "a built program", b"\xca\xfe\xba\xbe": "a built program",
    b"\xca\xfe\xba\xbf": "a built program", b"\xfe\xed\xfa\xcf": "a built program", b"\x7fELF": "a built program", b"MZ": "a built program",
    b"!<arch>": "a built library", b"PK\x03\x04": "an archive", b"\x1f\x8b": "an archive", b"\x28\xb5\x2f\xfd": "an archive",
    b"xar!": "an archive", b"BZh": "an archive", b"\xfd7zXZ": "an archive",
}
MOST_BYTES = 2_000_000


def check(folder: Path) -> list[str]:
    faults = []
    if not re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", folder.name):
        faults.append("the folder's name may only have small letters, digits and single dashes")
    for name in ("driver.json", "LICENSE", "TESTED.md"):
        if not (folder / name).is_file() or (folder / name).is_symlink():
            faults.append(f"{name} is missing")
    if not any(f.is_file() for f in (folder / "src").rglob("*")):
        faults.append("src has no source in it")
    for file in sorted(folder.rglob("*")):
        where = file.relative_to(folder)
        if file.is_symlink():
            faults.append(f"{where} is a link, only plain files are taken")
        elif file.is_dir():
            if file.suffix in (".kext", ".framework", ".app", ".dext"):
                faults.append(f"{where} looks like something built")
        elif file.is_file():
            data = file.read_bytes()
            if len(data) > MOST_BYTES:
                faults.append(f"{where} is larger than {MOST_BYTES // 1_000_000} MB")
            kind = next((what for start, what in BUILT.items() if data.startswith(start)), None)
            if kind:
                faults.append(f"{where} is {kind}, only source is taken")
            elif b"\0" in data:
                faults.append(f"{where} isn't text, only source is taken")
    if (folder / "driver.json").is_file():
        faults += check_description(folder / "driver.json")
    return faults


def check_description(file: Path) -> list[str]:
    def once(pairs):
        names = [name for name, _ in pairs]
        if len(names) != len(set(names)):
            raise ValueError("a field is there twice")
        return dict(pairs)

    try:
        said = json.loads(file.read_text("utf-8"), object_pairs_hook=once)
    except (ValueError, RecursionError) as e:
        return [f"driver.json can't be read: {e}"]
    if not isinstance(said, dict):
        return ["driver.json has to be one object"]
    faults = [f"driver.json: {name} is missing" for name in sorted(FIELDS - said.keys())]
    faults += [f"driver.json: {name} isn't a field" for name in sorted(said.keys() - FIELDS)]
    for name, pattern in PATTERNS.items():
        if name in said and not (isinstance(said[name], str) and re.fullmatch(pattern, said[name])):
            faults.append(f"driver.json: {name} doesn't have the right form")
    if "licence" in said and said["licence"] not in tuple(LICENCES):
        faults.append(f"driver.json: licence has to be one of {', '.join(sorted(LICENCES))}")
    if "hardware" in said:
        ids = said["hardware"]
        if not isinstance(ids, list) or not ids:
            faults.append("driver.json: hardware needs at least one device")
        else:
            faults += [f"driver.json: {one!r} isn't an exact device" for one in ids if not (isinstance(one, str) and re.fullmatch(HARDWARE, one))]
            if len({str(one) for one in ids}) != len(ids):
                faults.append("driver.json: a device is there twice")
    return faults


def check_all(root: Path) -> dict[str, list[str]]:
    found, ids = {}, {}
    for entry in sorted(root.iterdir()):
        if entry.name in ("README.md", ".DS_Store"):
            continue
        if entry.is_symlink() or not entry.is_dir():
            found[entry.name] = ["only folders with drivers belong here"]
            continue
        found[entry.name] = check(entry)
        try:
            one = json.loads((entry / "driver.json").read_text("utf-8"))["id"]
        except (OSError, ValueError, KeyError, TypeError, RecursionError):
            continue
        if isinstance(one, str):
            if one in ids:
                found[entry.name].append(f"{ids[one]} has the same id")
            ids.setdefault(one, entry.name)
    return found


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "drivers"
    found = check_all(root)
    for name, faults in found.items():
        print(f"{name}: {'fine' if not faults else ''}")
        for fault in faults:
            print(f"  {fault}")
    if not found:
        print("no drivers yet")
    return 1 if any(found.values()) else 0


if __name__ == "__main__":
    sys.exit(main())
