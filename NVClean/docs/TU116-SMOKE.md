# PR #334 on a GTX 1650 (TU116): the smoke test

For m1guelkx's GTX 1650 (`10de:2188`) on the PC that booted `4033433` to the desktop. It checks that PR #334 changes
nothing for Turing: family detection, BAR1 sizing and firmware loading were rewritten for Blackwell, and Turing must
still take exactly the path it took in build `8487728b4d03`.

**First, condition 5:** build `8487728b4d03` (commit `4033433`, unchanged on `agent/nvclean`) boots to the desktop on
this card again. That collection stays your working setup for the whole test; nothing below replaces it.

## Why it is safe on a card nothing of ours has run on

- **No firmware is shipped.** `build.sh` downloads NVIDIA's 620.70.06 `.run`, takes `gsp_tu10x.bin` and
  `ucodes_tu10x.bin` out of it on your machine and checks their SHA-256. Turing's firmware is embedded in the kext as
  in `4033433` (only Blackwell reads it from `/private/var/db/nvclean/`). Never upload the kext or the collection.
- **One boot at a time, then back by itself.** Every boot below uses `\anathema\xkc-try.bin` and
  `\anathema\xargs-try.txt` on the stick. The loader renames them to `xkc-tried.bin` / `xargs-tried.txt` *before* it
  starts the kernel, so the next power cycle boots your working `xkc.bin` and `xargs.txt` whatever happens in the test
  boot. The loader's boot report says `TEST BOOT: ... used once`.
- **The display comes last.** Boots 1 and 2 never touch the display engine; boot 3 starts GSP but leaves the boot
  screen alone; only boot 4 sets a mode.
- Nothing writes the card's VBIOS, EEPROM, fuses, clocks, power or fan settings: the driver has no code for any of
  them, and RM's own paths for them are not called.
- Use the same test installation as for `4033433`. A crash can damage the file system.

## Build

From the PR's head (build id must be `0d8fa2cccc49`; docs commits do not change it):

```
git fetch https://github.com/destinal/anathema agent/nvclean-blackwell && git checkout FETCH_HEAD
cargo build --release -p anathema-kextld
ANATHEMA_KEXTLD=$PWD/target/release/anathema-kextld tools/m27/kext/NVClean/build.sh   # host checks run first
```

Link the collection exactly as for `4033433` (HANDOFF.md, "Put it in a kext collection"): same `main`, same hook,
only `NVClean.kext` differs. Check the link reports the same unresolved symbols as your working collection and ends
below `0x6000000`.

Checked on our side before this was handed over (2026-12-20, this exact build `0d8fa2cccc49`, kext sha256 starts
`9eee01daecbe8b32`, 89-kext collection on the 26C62 headless disk, 3 unresolved AMFI symbols as usual): in QEMU with
the nv-mock device as a TU116 (`card=tu116`, `nvc_mock=1`, RM not started): 0 panics, "1920x1080 lit on the NVIDIA
card", record `result ok`, the surface at BAR1+0x7f0000 shown; in a plain QEMU VM (std VGA, no NVIDIA device): 0
panics, NVClean silent (no lines), boot reached userspace (launchd "Early boot complete", adb connected). Neither is
a real card: the mock has no GSP and no display engine.

## The boots, in this order

Each needs the one before it to pass. If one fails, stop, power off, and send the record (below): the next boot is
your working setup again.

| # | `xargs-try.txt` = your working boot line plus | Shows | Pass |
|---|---|---|---|
| 1 | `nvc=0` | the new collection boots with the kext present but off | desktop on the boot screen (the system log has `off (boot-arg nvc=0)`) |
| 2 | `nvc_gsponly=1 nvc_dbg=3` | family by device ID as before, embedded Turing firmware, GSP up, BAR1 test; display untouched | `result gsp-only`, `BAR1 test: PASSED`, no `PMC_BOOT_42` family line for 2188, desktop on the boot screen |
| 3 | `nvc_dbg=3` | the display, as in `4033433` | `result ok`, `stage display up`, `lit 1920x1080`, desktop at 144 Hz |
| 4 | nothing, cold boot (power off 30 s) | the same from cold | as 3 |

Optional afterwards: `nvc_60hz=1` (the 60 Hz path) and the undo path `nvc_stop=` at a display step; both were tested
only in QEMU so far. Skip them if you are short of time; they are not needed to merge.

## What to send back

After each boot (also after a crash, from the next boot):

```
grep -E "^(build|result|stage)|display|BAR1|firmware|family" /private/var/db/nvclean.state
tail -40 /private/var/db/nvclean.state          # nvclean.prev.state if a later boot came after it
```

Plus the loader's boot report line `TEST BOOT ...`, and a photo of the screen for boots 3 and 4. The state files hold
PCI and kernel addresses: read them before posting.

## Getting back if something sticks

- A hang or a black screen in a test boot: hold the power button, start again. The try files are already used up, so
  this boots the working setup.
- If the working setup itself misbehaves afterwards: from Linux, mount the stick's ESP and check that `\anathema\`
  holds no `xkc-try.bin` / `xargs-try.txt`, and that `xkc.bin` is your `8487728b4d03` collection. Adding `nvc=0` to
  `xargs.txt` leaves the card to the boot framebuffer whatever kext is in the collection.
