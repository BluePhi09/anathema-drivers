#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch the AMD firmware AnathemaRadeon embeds on the Radeon 860M (Krackan) and 880M/890M (Strix Point) from linux-firmware at a pinned tag,
checked by SHA-256 (never committed, never in the repo).

The files are AMD's, under LICENSE.amdgpu (redistributable in binary form with that notice), which is written next
to them. build.py embeds them only when FIRMWARE points at OUT_DIR; without it the kext has no firmware (QEMU tests).

usage: fetch_firmware.py OUT_DIR [krackan,strix]   (default krackan) writes OUT_DIR/amdgpu/<name>.bin and OUT_DIR/LICENSE.amdgpu
       then: FIRMWARE=OUT_DIR RADEON_CHIPS=<same list> build.py OUT
"""
import hashlib, os, sys, urllib.request

TAG = "20261019"
BASE = f"https://gitlab.com/kernel-firmware/linux-firmware/-/raw/{TAG}/"
# build.py's FW_FILES; SMU 14.0.4 has no file (an APU takes it from the BIOS), DCN's DMCUB is not needed without DC
KRACKAN = {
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
# Strix Point, Radeon 880M/890M (1002:150E); hashes taken from the same tag on 2026-12-19
STRIX = {
    "gc_11_5_0_pfp": "82ccf0265d841351183b011a79422799431f0c11f6d11165d64d7dfe404bda31",
    "gc_11_5_0_me": "338019a1fcdab39729e3f492ffc9f5970c2c81b12c8a4f431494ca28cfdadedf",
    "gc_11_5_0_mec": "5e022bae6638967d82e2b1077e3024f52bc83b3cb850aa31fba51469c7517c4c",
    "gc_11_5_0_rlc": "0dc8b6ef5530a4a53938c8baa0d49cd458607d95233237859fa98d44feb3e985",
    "gc_11_5_0_imu": "469add57cafead90ab1953d6039cd8e39bc50dfd78aa5fd78f019ccf66a0af41",
    "gc_11_5_0_mes_2": "f1ba70e8f45f0f1eb1c5a450b766adf5fc4f772c255d49a64682a6577153f5db",
    "gc_11_5_0_mes1": "c0ae823eb2f3801ba4f0115ff79711ed90a21e224a1f6b430b65ff5496f4225f",
    "psp_14_0_0_toc": "da82e510ba90b3939656ecd2092870e5eef1c1b71ad2a4b776bc9e57bae1f05f",
    "psp_14_0_0_ta": "f4a2687e1cd940b016e308bc87b9b840f845526d9ef21147416d89c1c72a7944",
    "sdma_6_1_0": "85f9f3714de68eee74cdf4852d709bc36a5c73a00e943b707bc2ce10d6b7bab4",
    "vcn_4_0_5": "4481b9b377bc7c06727032b826456f3e8b9f896792c696de77f9bf8018b164c9",
    "vpe_6_1_0": "10a900e43e8633bc1ebe03d2d88f9b3e2f96a43c1961b190023fa1d26423a41a",
}
SETS = {"krackan": KRACKAN, "strix": STRIX}


def get(path):
    with urllib.request.urlopen(BASE + path, timeout=60) as r:
        return r.read()


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    out = sys.argv[1]
    chips = (sys.argv[2] if len(sys.argv) == 3 else "krackan").split(",")
    if any(c not in SETS for c in chips):
        sys.exit(f"unknown chip in {chips}, known {sorted(SETS)}")
    FILES = {}
    for c in chips:
        FILES.update(SETS[c])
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
