#!/usr/bin/env python3
"""Writes list.json, the one list that the website, the Anathema app and the installer read.

    python3 tools/make_list.py            writes it
    python3 tools/make_list.py --check    fails when it isn't up to date

Everything in it comes from the drivers' folders. What installs a driver never trusts this file by itself: it takes the
signed copy, which also has a number, a date and the checksum of each built driver."""
import json
import re
import sys
from pathlib import Path

from check import HARDWARE, check_all

ROOT = Path(__file__).resolve().parent.parent


def tested(text: str) -> list[dict]:
    """The rows of TESTED.md that name a PC and one exact device."""
    rows = []
    for line in text.splitlines():
        cells = [c.strip().replace("|", "/") for c in re.split(r"(?<!\\)\|", line.strip().strip("|"))]
        if len(cells) >= 2 and cells[0] and re.fullmatch(HARDWARE, cells[1]):
            rows.append({"pc": cells[0], "hardware": cells[1]})
    return rows


def entry(folder: Path) -> dict:
    said = json.loads((folder / "driver.json").read_text("utf-8"))
    review = folder / "review.json"
    said |= json.loads(review.read_text("utf-8")) if review.is_file() else {"level": "new", "checkedBy": []}
    return said | {"folder": f"drivers/{folder.name}", "tested": tested((folder / "TESTED.md").read_text("utf-8"))}


def make(root: Path) -> str:
    # one that nobody has read yet isn't in the list
    drivers = [entry(f) for f in sorted(root.iterdir()) if f.is_dir()]
    drivers = sorted((d for d in drivers if d["level"] != "new"), key=lambda d: d["id"])
    return json.dumps({"format": 1, "drivers": drivers}, indent=2, ensure_ascii=False, sort_keys=True) + "\n"


def main() -> int:
    if any(check_all(ROOT / "drivers").values()):
        print("a driver's folder has a fault, run python3 tools/check.py")
        return 1
    file, text = ROOT / "list.json", make(ROOT / "drivers")
    if "--check" in sys.argv[1:]:
        if not file.is_file() or file.read_text("utf-8") != text:
            print("list.json isn't up to date, run python3 tools/make_list.py")
            return 1
        print("list.json is up to date")
    else:
        file.write_text(text, "utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
