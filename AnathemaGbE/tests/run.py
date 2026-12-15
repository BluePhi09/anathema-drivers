#!/usr/bin/env python3
"""Diskless AnathemaGbE smoke test. Requires clang++, ld.lld and QEMU with user networking."""
import argparse
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent


def check_ids():
    info = plistlib.loads((HERE.parent / "Info.plist").read_bytes())
    matches = info["IOKitPersonalities"]["AnathemaGbE"]["IOPCIMatch"].split()
    source = (HERE.parent / "AnathemaGbE.cpp").read_text(encoding="utf-8")
    ids = [dev + "8086" for dev in re.findall(r"\{(0x[\da-f]{4}), kMac", source)]
    if sorted(matches) != sorted(ids) or len(set(ids)) != len(ids) or "0x100e8086" not in ids:
        raise SystemExit("inconsistent device table and IOPCIMatch")


def build(directory):
    obj = directory / "guest.o"
    elf = directory / "guest.elf"
    subprocess.run([os.getenv("CXX", "clang++"), "--target=i686-none-elf", "-ffreestanding",
                    "-std=gnu++17", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
                    "-fno-rtti", "-fno-stack-protector", "-mno-sse", "-mno-mmx",
                    "-c", HERE / "qemu.cpp", "-o", obj], check=True)
    subprocess.run([os.getenv("LD_LLD", "ld.lld"), "-m", "elf_i386", "--image-base=0xff000",
                    "-Ttext=0x100000", "-o", elf, obj], check=True)
    return elf


def run(elf, nic, model):
    if sys.platform.startswith("linux") and subprocess.run(["pgrep", "-f", "^qemu-system"]).returncode != 1:
        raise SystemExit("QEMU slot unavailable")
    result = subprocess.run([
        os.getenv("QEMU", "qemu-system-x86_64"), "-machine", "pc,accel=tcg", "-nodefaults",
        "-display", "none", "-no-reboot", "-debugcon", "stdio", "-m", "64", "-kernel", elf,
        "-device", "isa-debug-exit,iobase=0xf4,iosize=4", "-netdev", "user,id=lan,restrict=on",
        "-device", f"{nic},netdev=lan,addr=04.0,mac=52:54:00:12:34:56,romfile=",
    ], stdout=subprocess.PIPE, text=True, timeout=20)
    print(result.stdout, end="", flush=True)
    # isa-debug-exit returns (value << 1) | 1. Ordinary QEMU failures can return 1.
    if result.returncode != 33 or model not in result.stdout or "PASS" not in result.stdout:
        raise SystemExit(f"{nic} failed (exit {result.returncode})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, help="use an already compiled qemu.cpp guest")
    args = parser.parse_args()
    check_ids()
    with tempfile.TemporaryDirectory() as tmp:
        guest = args.elf or build(Path(tmp))
        if bytes.fromhex("02 b0 ad 1b") not in guest.read_bytes()[:8192]:
            raise SystemExit("missing Multiboot header in first 8 KiB")
        run(guest, "e1000", "82540EM")
        run(guest, "e1000e", "82574L")
