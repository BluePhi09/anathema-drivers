#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch the AMD firmware AnathemaRadeon embeds on the Radeon 860M (Krackan), 880M/890M (Strix Point) and the Vega APUs (Raven to Barcelo) from linux-firmware at a pinned tag,
checked by SHA-256 (never committed, never in the repo).

The files are AMD's, under LICENSE.amdgpu (redistributable in binary form with that notice), which is written next
to them. A file that is there already with the right hash is kept. build.py embeds them only when FIRMWARE points at OUT_DIR; without it the kext has no firmware (QEMU tests).

usage: fetch_firmware.py OUT_DIR [krackan,strix,raven,raven2,picasso,renoir,green_sardine]   (default krackan) writes OUT_DIR/amdgpu/<name>.bin and OUT_DIR/LICENSE.amdgpu
       then: FIRMWARE=OUT_DIR RADEON_CHIPS=<same list> build.py OUT
"""
import hashlib, os, sys, time, urllib.error, urllib.request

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
# The Vega APUs; hashes taken from the same tag on 2026-12-23. VCN is not driven, so its file is not fetched; the SMU has none (BIOS).
# Raven (1002:15DD); kicker: the RLC file for newer SMU firmware
RAVEN = {
    "raven_ce": "7770a26a59c84048f109765410d64dbfdefc313a448a400b92fabcee3f4eff7a",
    "raven_pfp": "7e05268b13337c3aa1701126f9052f7fdd7dd7d9bb3166c2cee2abd85b9dc183",
    "raven_me": "2e955e860ccbacbf2163c467da53410b186cebfc1cf30c41b3e6db5a76017a51",
    "raven_mec": "c51f958b8379d4890fc66251ab3a04ea0b24e8871f2f7b09ad7b41ea22f1d899",
    "raven_mec2": "c51f958b8379d4890fc66251ab3a04ea0b24e8871f2f7b09ad7b41ea22f1d899",
    "raven_rlc": "4bd15ce9e27af4e0e6bcfac44ba3b219816073f88990469b5f807d8e33bd1479",
    "raven_sdma": "c7f19468456f1054fb7858f9bce82ce7245c455fe7e049f9e9397989d104372d",
    "raven_asd": "d14657147433c7d1d94b90b0ffa2e1e08e23c1af78a237d104bf8c6320166b11",
    "raven_ta": "1a069344915518494bc9ebd33ea80fd1838e0d533630e84ebed59e8b853c6b8e",
    "raven_kicker_rlc": "fac145d69ea654c75d7c0e307cf0ae2ea2aabb5d68977b0b27da2c6fa0f3ae63",
}
# Raven2 (1002:15DD and 15D8 by revision)
RAVEN2 = {
    "raven2_ce": "eb6f47850eccb751cb5f949c09550fc28b5ff8802c36d3b952a5a36c5d342098",
    "raven2_pfp": "29ec75eb4599bfd9a483d90c9b3deb7f1448d014974e387189a5e54f91a7ec28",
    "raven2_me": "1d5f3b34fdd27735dce1b62b20dfceadd98eaeb94f95684c095cc2ab6d2b6864",
    "raven2_mec": "d1e4d3a766e8e7a539431fdc84ad9b87cb51817a644bdc0c616ef782e62696c0",
    "raven2_mec2": "d1e4d3a766e8e7a539431fdc84ad9b87cb51817a644bdc0c616ef782e62696c0",
    "raven2_rlc": "370b453daf80ae22b40451b98454a4a2c9d1dd3168a5ab664509a25493070e73",
    "raven2_sdma": "d15abea9f0060f7d8771013176c69dfe6796bd2fa29b59a3fd7796cf12362187",
    "raven2_asd": "3594c98bd86656e223c3bea55dc040ace63c349caaf792f103bd66a8728c57c1",
    "raven2_ta": "bc7a8b0fe15faa97fa6f7822263218ca94b387c16304bad7d674c166899a3a97",
}
# Picasso (1002:15D8); rlc_am4: on desktop boards
PICASSO = {
    "picasso_ce": "7770a26a59c84048f109765410d64dbfdefc313a448a400b92fabcee3f4eff7a",
    "picasso_pfp": "7e05268b13337c3aa1701126f9052f7fdd7dd7d9bb3166c2cee2abd85b9dc183",
    "picasso_me": "2e955e860ccbacbf2163c467da53410b186cebfc1cf30c41b3e6db5a76017a51",
    "picasso_mec": "c51f958b8379d4890fc66251ab3a04ea0b24e8871f2f7b09ad7b41ea22f1d899",
    "picasso_mec2": "c51f958b8379d4890fc66251ab3a04ea0b24e8871f2f7b09ad7b41ea22f1d899",
    "picasso_rlc": "fac145d69ea654c75d7c0e307cf0ae2ea2aabb5d68977b0b27da2c6fa0f3ae63",
    "picasso_sdma": "c7f19468456f1054fb7858f9bce82ce7245c455fe7e049f9e9397989d104372d",
    "picasso_asd": "e84bcd8bc22af833006d5d0d1df85dc155d8288dae03dbafc68146106f7ba55c",
    "picasso_ta": "93063b85f968b3c72ea03ca7fcfe05fd06374937db3817cfedcb4c61eb2687f2",
    "picasso_rlc_am4": "919c8a8d0d9fe0bd02129173f235efb63cebbe7014c9e32de088c6485cf61410",
}
# Renoir and Lucienne (1002:1636, 164C)
RENOIR = {
    "renoir_ce": "d98bbdfb47fc6134622ebc1f69ae0494dd3c1a5119a0b63d22f0c01bfe60b78e",
    "renoir_pfp": "6551ea996a298fb9dd2072cdaa140187ee8e0b9f220bbd691fbe23c094a87539",
    "renoir_me": "f066821b6703dd3bbc203db7440978e274cd985da2f6b42980ddc41a7ebb0233",
    "renoir_mec": "0e4c6712f75af494c3fd70386bc07739cab3aafd77c4fe8efb46c0bc1ae4eba6",
    "renoir_rlc": "66f4397c2e9d19af245f9da290c8678eb1a51cc815fa7864a9383c2cd0db319d",
    "renoir_sdma": "cba8658ea950a99115ca46ee88c9622240632a0ca1731abbcd18b6d9be9e09de",
    "renoir_asd": "ebe32baa51bc1fa04dc4df6d7e1f90a3ebb6b0e8931aeb40fc838e0ba2e2c192",
    "renoir_ta": "6a35ce07ed4b19d3e9929d0c34266bc38e604d28a130f1df4fd296c510c6811e",
}
# Cezanne and Barcelo (1002:1638, 15E7)
GREEN_SARDINE = {
    "green_sardine_ce": "3bba10cff48ec51eb63e78078456596258c9fea2e8b38d91d02be66c0aca70fd",
    "green_sardine_pfp": "94e1474b3c8d422e35661d2d584297d891464c173ebf4ad45536277bdf7bdcdc",
    "green_sardine_me": "671af908c8d631e659895d62db2e6bffc1d2c87d6db4c08246be0216f468fb9c",
    "green_sardine_mec": "0e4c6712f75af494c3fd70386bc07739cab3aafd77c4fe8efb46c0bc1ae4eba6",
    "green_sardine_rlc": "66f4397c2e9d19af245f9da290c8678eb1a51cc815fa7864a9383c2cd0db319d",
    "green_sardine_sdma": "cba8658ea950a99115ca46ee88c9622240632a0ca1731abbcd18b6d9be9e09de",
    "green_sardine_asd": "ebe32baa51bc1fa04dc4df6d7e1f90a3ebb6b0e8931aeb40fc838e0ba2e2c192",
    "green_sardine_ta": "53ad33b376b85b90f858c8cc3b4bc6c709135b4bd37340ed69b1f00fecd6626b",
}
SETS = {"krackan": KRACKAN, "strix": STRIX, "raven": RAVEN, "raven2": RAVEN2, "picasso": PICASSO, "renoir": RENOIR,
        "green_sardine": GREEN_SARDINE}


def get(path):
    for wait in (30, 60, 120, 0):
        try:
            with urllib.request.urlopen(BASE + path, timeout=60) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            if e.code != 429 or not wait:  # "too many requests": the server lets some 30 files through at a time
                raise
            time.sleep(wait)


def have(path, want=None):
    """is the file there from an earlier run, whole (want: its hash)? A second build then needs no server"""
    try:
        data = open(path, "rb").read()
    except OSError:
        return False
    return hashlib.sha256(data).hexdigest() == want if want else b"Advanced Micro Devices" in data


def put(path, data):
    open(path + ".part", "wb").write(data)
    os.replace(path + ".part", path)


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
        path = os.path.join(out, "amdgpu", n + ".bin")
        if have(path, want):
            continue
        data = get(f"amdgpu/{n}.bin")
        h = hashlib.sha256(data).hexdigest()
        if h != want:
            sys.exit(f"amdgpu/{n}.bin: sha256 {h}, expected {want}")
        put(path, data)
    if not have(os.path.join(out, "LICENSE.amdgpu")):
        put(os.path.join(out, "LICENSE.amdgpu"), get("LICENSES/LICENSE.amdgpu"))
    print(f"{len(FILES)} files from linux-firmware {TAG} in {out}/amdgpu (AMD, LICENSE.amdgpu): do not commit")


if __name__ == "__main__":
    main()
