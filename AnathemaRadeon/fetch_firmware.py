#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch the AMD firmware AnathemaRadeon embeds on the Radeon 860M (Krackan) from linux-firmware at a pinned tag,
checked by SHA-256 (never committed, never in the repo).

The files are AMD's, under LICENSE.amdgpu (redistributable in binary form with that notice), which is written next
to them. build.py embeds them only when FIRMWARE points at OUT_DIR; without it the kext has no firmware (QEMU tests).

usage: fetch_firmware.py OUT_DIR      writes OUT_DIR/amdgpu/<name>.bin and OUT_DIR/LICENSE.amdgpu
       then: FIRMWARE=OUT_DIR build.py OUT
"""
import hashlib, os, sys, urllib.request

TAG = "20261019"
BASE = f"https://gitlab.com/kernel-firmware/linux-firmware/-/raw/{TAG}/"
# build.py's FW_FILES; SMU 14.0.4 has no file (an APU takes it from the BIOS), DCN's DMCUB is not needed without DC
FILES = {
    "gc_11_5_2_pfp": "baee1456dd1800cdaedd4998c2dd7d76cdc0cf0ec928679fe67b02485905ea2c",
    "gc_11_5_2_me": "cab2999186d26c0e9a3d46b5a43d2854d88be880cb764c096ad2b43038566384",
    "gc_11_5_2_mec": "9691d7bff5d2c933d8eecb7d171635612a76a2dd1441cffcd65a8a02bdb5a2c5",
    "gc_11_5_2_rlc": "c9ad70b8ac309257cb8929bb6b4efa6b551ec1e5229d7a419332a9797f31fc9e",
    "gc_11_5_2_imu": "fb684842839c61a0706a19df8e15eb8afc17e20c14267eb71e7d7d824c180acf",
    "gc_11_5_2_mes_2": "cb5cd48191809aa8a2290a79d5e3fc2a540b2ed1f57a753c2f0f28915743d1cd",
    "gc_11_5_2_mes1": "b1bae04df479014e601c8a67ea17befd81ab67fd9300aa604085172ef816b9e8",
    "psp_14_0_4_toc": "bbb69c7d83f4400abdd644a9f16238ed0d35d453a2fcf57796ae70e1cd258d7d",
    "psp_14_0_4_ta": "f4a2687e1cd940b016e308bc87b9b840f845526d9ef21147416d89c1c72a7944",
    "sdma_6_1_2": "5947d78eb308a3f6a62d772c5a6493b21439c73eac139f9c22f080f660b4f4f3",
    "vcn_4_0_5": "4481b9b377bc7c06727032b826456f3e8b9f896792c696de77f9bf8018b164c9",
    "vpe_6_1_3": "e4545e48016f8cce1d41aef39e00d81c3c11a72a14f0ca4e0bd1a18f43b84bb9",
}


def get(path):
    with urllib.request.urlopen(BASE + path, timeout=60) as r:
        return r.read()


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    os.makedirs(os.path.join(out, "amdgpu"), exist_ok=True)
    for n, want in FILES.items():
        data = get(f"amdgpu/{n}.bin")
        h = hashlib.sha256(data).hexdigest()
        if h != want:
            sys.exit(f"amdgpu/{n}.bin: sha256 {h}, expected {want}")
        open(os.path.join(out, "amdgpu", n + ".bin"), "wb").write(data)
    open(os.path.join(out, "LICENSE.amdgpu"), "wb").write(get("LICENSES/LICENSE.amdgpu"))
    print(f"{len(FILES)} files from linux-firmware {TAG} in {out}/amdgpu (AMD, LICENSE.amdgpu): do not commit")


if __name__ == "__main__":
    main()
