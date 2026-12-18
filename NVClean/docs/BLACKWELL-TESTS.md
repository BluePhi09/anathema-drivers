# Blackwell: the first test boots

Nothing here has run on a Blackwell card yet. This is the plan for the first card, an RTX PRO 4000 Blackwell
(10de:2c34, GB203, 24 GB) in a Dell XPS 8700 (i7-4790K Haswell, Lynx Point-H, PCIe 3.0 x16), and later an RTX 5060 Ti
(10de:2d04, GB206, 16 GB). Do not start before the card is fitted and the lab (network boot, power switch, serial) is
wired and the lab's owner says so.

## 0. Before the first macOS boot: what the machine gives the card

From a Linux boot on the Dell (the lab's network-booted Linux, or a live stick), save `lspci -vvv -s <gpu>`, the root
port's `lspci -vvv`, `/proc/iomem` and `dmesg | grep -i -E "bar|resiz|pci 0000:01"`. Write down:

- BAR0, BAR1 and BAR3: address and size. BAR1 on a 24 GB card with resizable BAR on could be 32 GB; with it off,
  256 MB. The XPS 8700's 2013-era firmware may have no "Above 4G decoding": then BAR1 must be 256 MB below 4 GB, or
  the card gets no BAR1 at all (and NVClean leaves it alone: "has no address assigned").
- The Resizable BAR capability (supported sizes, current size).
- The root port's prefetchable window, and the CPU's physical address width (39 bits on Haswell: 512 GB).
- That the UEFI GOP runs on the NVIDIA card and the boot screen is on it (BIOS: primary display PCIe, not the HD 4600).
  NVClean takes the card only when the boot screen lies in its BAR1.

## 1. Build and install

```
ANATHEMA_KEXTLD=... tools/m27/kext/NVClean/build.sh          # host checks run first; kext in $NVC_WORK
```

- Link the kext into a collection as HANDOFF.md says; check it ends below 0x6000000.
- Copy `$NVC_WORK/fw/gsp_ga10x.bin` and `ucodes_ga10x.bin` to `/private/var/db/nvclean/` on the Dell's macOS (after
  a boot without the driver, or written into the disk image the lab's imager writes). The driver checks size and
  SHA-256 and says which file is missing or wrong.
- Boot line: the lab's usual one plus `nvc_dbg=3`. Use the one-boot files (`xkc-try.bin`, `xargs-try.txt`) or the
  lab's signed network payload, never the working setup.

## 2. The boots, in this order

Each step needs the step before it to pass. Record the result line of every boot (section 3). A step that fails stops
the series until the cause is known.

| # | Boot args added | What it shows | Pass |
|---|---|---|---|
| 1 | `nvc=0` | the collection boots with the kext present | desktop on the boot screen |
| 2 | none, firmware files deliberately absent | family detection, firmware refusal path | record: `PMC_BOOT_42 0x1b3.....: Blackwell GB20x`, firmware "not found", `result failed`, boot screen keeps working |
| 3 | `nvc_gsponly=1` | FSP boot of GSP, BAR1 bind registers, PRAMIN at 0x10FD40, format-3 page walk, BAR1 test, BAR1 back to physical | `result gsp-only`, `BAR1 test: PASSED`, boot screen back after the start |
| 4 | `nvc_gsponly=1`, 5 cold boots | the same, repeatable | 5 of 5 |
| 5 | `nvc_stop=0x801e01` | the display start undoes itself on a real Blackwell card | boot screen back, `result failed`, no hang |
| 6 | none | the display | `result ok`, `stage display up`, the monitor at its preferred mode |
| 7 | none, 10 boots in a row (5 warm, 5 cold by the lab's power switch) | reliability | 10 of 10 `result ok` |
| 8 | `nvc_60hz=1`, then HDMI instead of DisplayPort | other paths | `result ok` |
| 9 | `nvc_bar1mb=0` (only if BAR1 > 256 MB) | RM's own BAR1 use, static BAR1 when BAR1 > VRAM | `result ok`, or a record that shows which layer lost the writes |

Then the same series on the RTX 5060 Ti (in the owner's own PC, by hand).

What to look at when a step fails:

- **No GSP** (`rm_init_adapter` FAILED, `RmInitAdapter failed!` in errors): the FSP lines in the errors (RM waits for
  FSP's secure boot, then for GSP's target mask release). The lab's hypervisor can trace MMIO to BAR0 around it.
- **BAR1 test fails**: the pinned lines say which layer: the walk "not valid" or "no page table" = nothing mapped
  in the GPU (layer C); the PRAMIN read of the test buffer shows the pattern while BAR1 does not = the write did not
  reach the card (host or root port: check `bar1_reach` lines and the root port window); the pattern found elsewhere
  = an offset mix-up (static BAR1, should be off by default).
- **Frozen boot screen**: the BAR1 block lines (`0x%08x:%08x`, HIGH:LOW on Blackwell). LOW bit 9 set = still virtual.
  The restore writes LOW with bits 11:9 cleared and then rewrites HIGH, as NVIDIA's bind does; if the screen stays
  frozen with bit 9 clear, the HIGH write is the next suspect (NVIDIA's own teardown writes only LOW).
- **Reset or hang**: the hypervisor's dump (exit reason, RIP, the last MMIO trace) plus the record's last trace line.
  The record's "last restart" line reads AMD's reset status and says nothing on this Intel board.

## 3. What to keep from every boot

- `grep -E "^(build|result|stage)|display|PMC_BOOT|BAR1|firmware" /private/var/db/nvclean.state`, and the whole
  `nvclean.state` and `nvclean.prev.state` (they hold PCI addresses and kernel addresses: read before posting).
- The serial log of the boot, and the hypervisor dump if there was one.
- A line per boot in the lab's results table: date, build id, card, boot args, warm/cold, `result`, `stage`, seconds to
  `display: lit`, and anything new in `errors:`.
