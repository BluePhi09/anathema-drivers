# SPDX-License-Identifier: MIT
"""Check the real build script's link inputs without an SDK or any firmware."""
from itertools import product
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

optional = {"QWX_FW_DIR": "qwx", "MT76_FW_DIR": "mt76", "RTW88_FW_DIR": "rtw88", "RTW89_FW_DIR": "rtw89"}
station = set("bssparams wpa pmf sae c_sha1 c_hmac c_aes c_ccmp c_key_wrap c_pkcs5_pbkdf2 c_cmac c_sha2 c_ec_p256_m31".split())
intel = set("intel_backend fw devices pnvm amrr fw_blob".split())
tracked = station | intel | {"no_intel"} | {f"marker_{b}" for b in optional.values()}

# Only the final link needs to leave a file. Record its arguments there.
tools = r"""
xcrun() { echo /unused; }
python3() { :; }
clang() { :; }
clang++() {
    case " $* " in
        *" -kext "*) printf '%s\n' "$@" > "${!#}" ;;
    esac
}
source "$0"
"""

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    script = root / "build.sh"
    shutil.copyfile(Path(__file__).resolve().parents[1] / "build.sh", script)
    (root / "Info.plist").touch()
    # Each optional backend contributes a marker instead of compiling its sources.
    for backend in [*optional.values(), "ath9k", "ath10k", "dvm"]:
        folder = root / "src" / backend
        folder.mkdir(parents=True)
        (folder / "build.inc").write_text(f"cxx1 unused marker_{backend}\n")

    for enabled, *flags in product((False, True), repeat=1 + len(optional)):
        selected = {var: "none" for var, flag in zip(optional, flags) if flag}
        env = dict(PATH=os.environ["PATH"], ANX_INTEL_SRC=".", IWL_FW="Info.plist",
                   NO_INTEL="" if enabled else "1", **selected)
        subprocess.run(["bash", "-c", tools, script], cwd=root, env=env, check=True)
        args = (root / "build" / "AnxWiFi80211").read_text().splitlines()
        objects = [Path(s).stem for s in args if s.endswith(".o")]
        actual = set(objects)
        expected = {f"marker_{optional[v]}" for v in selected}
        expected.update(intel if enabled else {"no_intel"})
        if enabled or selected:
            expected.update(station)
        if (actual & tracked) != expected or len(objects) != len(actual):
            raise SystemExit(f"FAIL intel={enabled}, {sorted(selected)}: missing {sorted(expected - actual)}, "
                             f"unexpected {sorted((actual & tracked) - expected)}, duplicates {len(objects) - len(actual)}")
print("AnxWiFi80211: checked link inputs for all 32 backend combinations")
