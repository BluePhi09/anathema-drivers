#!/usr/bin/env python3
"""rtw88_fw_blob.S and rtw88_fw_table.cpp from Realtek's firmware files: ../rtw89/fw_blob.py (read there what it checks) with this
backend's files and names. Files that FWDIR hasn't got are left out: a build for one card needs one.

usage: fw_blob.py FWDIR OUTDIR
"""
import importlib.util
import os
import re
import sys

# linux-firmware's rtw88/, unpacked: name -> SHA-256 and size
FILES = {
    "rtl8723befw_36.bin": ("adba42ade555a5e4383373b76706443f27bf0f006fbc296a640c7155192febf2", 31762),
    "rtw8723d_fw.bin": ("9c64e079815a333a3f7b731be7cc0be65206ebc883891659dc8ff5ed36a5e2f5", 28884),
    "rtw8821c_fw.bin": ("2ef409bc418549fcf294061dd0cae1fc22fd9da79b60524950b25de18732f3f0", 139472),
    "rtw8822b_fw.bin": ("a72da690597bfa99d8eb6fc2ab090d18d8ad92ac2befd35db1c9e3662d8d8418", 161240),
    "rtw8822c_fw.bin": ("3deecb31210986d98cdbfb000391e08d602a6eee4ffc883969faa2b907ab03ba", 202600),
}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1:]
    spec = importlib.util.spec_from_file_location("blob", os.path.join(os.path.dirname(os.path.abspath(__file__)), "../rtw89/fw_blob.py"))
    blob = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(blob)
    blob.FILES = {n: v for n, v in FILES.items() if os.path.exists(os.path.join(src, n))}
    if not blob.FILES:
        sys.exit(f"Realtek firmware: none of {', '.join(FILES)} in {src}")
    sub = os.path.join(out, "rtw88")
    os.makedirs(sub, exist_ok=True)
    sys.argv = [sys.argv[0], src, sub]
    blob.main()
    for n in ("fw_blob.S", "fw_table.cpp"):
        with open(os.path.join(sub, "rtw89_" + n)) as f:
            t = re.sub(r"(\b|_)rtw89_fw(\d+\b(?!\.bin))", r"\1rtw88_fw\2", f.read())
        with open(os.path.join(out, "rtw88_" + n), "w") as f:
            f.write(t)


if __name__ == "__main__":
    main()
