# NVClean: where it stands and how to continue

NVClean is a clean-room, MIT-licensed display driver for NVIDIA Turing cards on macOS 27.3 under Anathema. It runs
NVIDIA's own open kernel modules (620.70.06) and GSP firmware under a macOS OS layer written for this driver.

m1guelkx started it on a GTX 1650. Anyone may continue on this branch.

## Result so far

**It lights a GTX 1650 at its native mode, 1920x1080 at 144 Hz, and macOS reaches the desktop.** On the card so far:

| Build | Commit | On the card |
|---|---|---|
| `8487728b4d03` | the one that added this file | desktop, 18 December 2026 |
| `adcb408f3ee3` | `ee655af` | desktop, 20 December |
| `01723934c806` | `2e0c968`, `agent/nvclean-turing` | desktop, lit at 7.9 s; the test PC's normal build since. Linked again without the `lifs` shim: lit at 7.805 s |
| `a5ccea33a663` | `1be76ca`, this branch | desktop, and **the first GPU work on a Turing card**: `nvc_gputest=1` passed 9 of 9 steps, 21 December (below) |
| `a5ccea33a663`, linked without the IOHIDFamily override | the same | desktop, lit at 7.644 s, 21 December; keyboard and mouse work, also after unplugging them and plugging them in again |
| `0115a4f4c01d`, linked without the IOHIDFamily override | `884a5a2`, this branch | desktop, and **the second GPU test with the fault step passed 11 of 11**, 21 December (below) |
| `0115a4f4c01d`, the same file | the same | **a program's own GPU work, through the user client: `agpu-smoke` basics 46/46, limits 44/44, speed 38/38**, 22 December. The boot before it panicked after 42.7 s (below) |
| `e8c5e9b21160`, linked without the IOHIDFamily override | `e239e358`, `agent/nvclean-turing-gpu` with `main` | desktop, lit at 7.713 s, and **every part of `agpu-smoke` but `fault`, 168 of 168, `race` for the first time; NVK 33 of 33**, 22 December (below) |
| `e8c5e9b21160` with `AnathemaMetalNub`, `anametal=1` | the same, `agent/nvclean-turing-metal` | desktop, lit at 7.440 s, and **Metal for single programs, 150 of 150**, 23 December (03:01 UTC), first try (below) |
| `0d8fa2cccc49` | `8f003cdb`, PR #334 | all four boots of [docs/TU116-SMOKE.md](docs/TU116-SMOKE.md): GSP only with 0 of 4 words wrong in the BAR1 test, and the display at 15.2 and 15.4 s, the last one after 45 s without power |

**On the GTX 1650, by the driver's own tests, each with its data checked, one boot each:** a channel, a semaphore, copies, a compute program; then a 3D clear, copies in blocks,
a full ring, two channels that wait for each other, large copies, 100 rounds without a leak, and a bad address that the driver survives. **Through the user client (what programs use):** `agpu-smoke`'s basics,
limits and speed, two boots, and `race`, one boot. **Vulkan, through NVK, two boots:** copies, semaphores, fills, sparse, images, a compute shader and a draw. Not run on it: `fault`, anything longer than these tests. **Metal, one boot:** 150 checks (below).

## `main` merged into this branch (22 December 2026)

`main` has had NVClean since PR #421, without this branch. `90070036` of it is merged here. **The merged code has booted on the GTX 1650 and passed there** (below). Both sides are in it:

- **From here:** the early hold of the screen, the record with its writer thread, time budget and history, the skip rule, the panic screen, the orderly end of a failed start, the
  driver's GPU tests, Turing's compute program, the checks and refusals that say what RM refused, `agpu-smoke --limits/--speed/--log`.
- **From `main`:** the display pipe for WindowServer on Blackwell (`scanpipe.cpp`, `cardcopy.cpp`; by itself on GA104, GA107 and GB20x, on Turing only with `nvc_accel=1`: README, "The desktop on the card"), interface 1.3 with surface twins, large RM buffers in one
  piece, the stack watch, map handles that are never used again (they end the crash of `agpu-smoke --race`, which was the program's: IOKit gives a program one mapping per buffer).
- **Who may open the GPU interface is as on `main`:** root, WindowServer and the user who is logged in. `nvc_gpuclient=0` narrows it. Channels in total: 256.
- **One rule made of two, the record:** a stage or an error line is on the drive before the start goes on, a writer thread follows with the rest, and after a boot that died in the start every line waits.
- **An open that comes too early** waits under our lock, also `main`'s new wait in `newUserClient`.

**Pull request #440** brought this to `main` on 23 December 2026. Work went on in `agent/nvclean-turing-metal`, from `b5e73611`.

**On the card, one boot, 22 December (build `e8c5e9b21160`, the normal line):** desktop, lit at 7.713 s, 1920x1080 at 143.981 Hz. `agpu-smoke` **168 of 168**: basics 46, limits 44, speed 38, and for the
first time on Turing `race` 40. NVK's probe and 33 of 33 checks. `fault` was not run, and nothing ran longer than these tests.

| `race`, on the GTX 1650 | Made and freed | Uses that worked | Refused | Any other answer |
|---|---|---|---|---|
| channels | 79 | 2063 | 10902 | 0 |
| buffers | 1194 | 6965 | 50499 | 0 |
| sync objects | 2833 | 107468 | 40347 | 0 |

Copies in that boot: RAM to video 13.4 GB/s once warm, video to RAM 13.2, video to video 49.4, 3D clear 71.4. The most stack a thread had in use was 10488 of 16384 bytes, counting the kernel's part. Tested before the boot:

- **Host:** all six checks, clientcheck as both card families; clientcheck with the address and undefined-behaviour sanitizers, four runs for each family; AnathemaAccel's policy test.
- **QEMU, this file:** login screen with the normal line. No card, so the driver does nothing there.
- **QEMU, a private variant with a faked card** (the same sources): 144 Hz hand-over, undo, WindowServer opening before, during and after the start, an open that gives up, a failed start, `nvc_stop`, a panic in the
  mode set, a start that hangs; a panic during the start and one 20 s after it, each with the right first line; a reset during the start and the record of the next boot; the GPU test, 11 of 11, and the boot that
  skips it after a reset in it. The user client in the kernel, 220 of 220 checks, with channels, buffers (mapped through IOKit) and sync objects freed while four
  threads use them. In a logged-in macOS: every limit of `agpu-smoke --limits`; `--sync` passes for the logged-in user without root, another user is refused; NVK loads and sees the card. That faked card computes nothing, so
  everything that checks computed data fails there by design, and `agpu-smoke --race` skips itself.

New in the start for this card: RM's large buffers are one piece of memory (`3f64c21b`), and the record waits less (`be0f2eb7`). If the kernel has no free piece that large, not even an unaligned one, the buffer is made
in pieces, RM gets no mapping for it, and the start ends with the boot screen's picture; the builds before would have gone on.

## Metal for single programs on TU116 (22 and 23 December 2026)

**It passed on the GTX 1650 on the first try, one boot, 23 December, 150 of 150:** state 4, gate 2, compute 39, runtime 43, render 54, picture 1, window 1, speed 2, ending 2, desktop 2. Installed and tested in the same boot. Only programs that ask for it get a Metal device; the desktop stays drawn by the processor. Everything is in
[docs/METAL-TU116.md](docs/METAL-TU116.md): why `AnathemaMetalNub` publishes it, how to build, install, undo and test, what passed in QEMU, and what the installation does to the system's protection.

- `tools/nvk/build.sh`, then `tools/metal/build.sh`: the folder `metal` for the stick (`i` installs, `m` tests) and the kext for the collection.
- The boot is the tested driver `e8c5e9b21160` plus that kext, with ` anametal=1` added to the boot line. Way back: the collection and line without them. The installed files do nothing there.
- **The test window ran at 15.6 frames a second**, with 63.7 ms of each frame spent waiting for a free picture (`nextDrawable`), while the card draws the same size offscreen in 0.73 ms. The card waits; the desktop's
  processor-drawn compositor is the likely reason, to be measured.

**Next:** a desktop drawn by the card.

**For whoever rebases on this (destinal's GA10x work):** `regs.h`, `nv.c`, `gpuclient.cpp` and `gpulimit.cpp` are exactly `main`'s, and so is the race test in `agpu-smoke.c`. What differs from
`main` in the other files of that work, and why it has to:

| File | Lines +/- | What |
|---|---|---|
| `src/nvos/gpu.c` | 72/10 | **rewritten: `nvc_gpu_stop`, `nvc_gpu_interrupt`.** A failed start ends in the order Linux uses, with no interrupt, timer or work item left over; before, one could use freed memory. `mk_screen_hold` can say no: WindowServer has the screen already |
| `src/nvos/accel.c` | 31/6 | additions: `noteFailure`, `nvc_accel_chan_info`. **`doorbellCheck` runs on every family, not only with `mmu_ver == 3`**; the saved context's GP words are printed for that one only |
| `src/nvos/check.c` | 13/9 | what `nvc_sync` means when it is not given; `times_seen` can be called by two threads |
| `src/rm/accel_rm.c` | 6/2 | channel RAM is read only where RM says that it exists: on Turing the offsets are other registers |
| `src/mk.h` | 18/2 | declarations; `mk_screen_hold` returns an int |
| `src/nvos/family.c` | 1/1 | a comment |
| `tools/agpu-shader.h`, `agpu-shader-gen.c` | new layout | one row for each compute class instead of one program: a new family adds a device to the generator and gets a row (`agpu_shader_for(class)`) |
| `tools/gpumodel.h`, `rmmodel.h` | 15/10, 13/11 | the model takes the program of the class it is asked for; 20 channels instead of 8, for `--limits` |
| `tools/clientcheck/clientcheck.cpp` | 4/3 | runs `--limits` and `--speed` too; waits for a closed connection's memory |

## The first GPU work on Turing (21 December 2026)

It is `agent/nvclean` (`e443c6ee`, with PR #334) + `agent/nvclean-turing` (`2e0c968`) + destinal's `agent/nvclean-sysmem-maps` (`d32b65a3`) and their
test fix `c71ba0bf`. Build `a5ccea33a663` of it has had one boot on the GTX 1650, with the GPU test. destinal is preparing one PR to `main` that includes this branch;
nobody merges it on their own.

New here:

- **`nvc_gputest=1`**: the driver tests the GPU by itself, once the desktop is there, and writes `/private/var/db/nvclean.gpu` (README, "The GPU test";
  `src/nvos/gputest.c`). It is in the driver because it then needs no program on a volume that mounts, no login and no second boot.
- **A compute program for Turing** (class 0xC5C0): `tools/agpu-shader-gen.c` makes one for each class with Mesa's compiler, into
  `tools/agpu-shader.h`. The Blackwell one is unchanged.
- **Every Turing value of the GPU path has a public source**: [docs/SOURCES.md](docs/SOURCES.md).
- The doorbell is compared with RM's on Turing too; registers that only Ampere and later have are not read on Turing.

What each test proves:

| Test | Shows | Does not show |
|---|---|---|
| Host (`build.sh` runs them: hostcheck, synccheck, accelcheck, clientcheck, gputestcheck) | the driver's logic over a model of RM and the GPU, as Turing and as Blackwell; each RM call refused and hung once, wrong data, a killed channel, a power cut at each write | that the card or RM agrees with the model |
| QEMU, the plain build | the build boots to the login screen. There is no NVIDIA card in it, so the driver does nothing | anything about the GPU |
| QEMU, a private test variant with a faked card | the real kernel side: threads, file, flushes, the hand-over of the screen, panics and resets | anything about the GPU |
| The card | everything else | |

Results for build `a5ccea33a663` (the sources of commit `1be76ca`; later commits change only documents), 21 December 2026:

- **Host:** all five checks pass, clientcheck also with the address and undefined-behaviour sanitizers (`SAN=1`, needs
  `ASAN_OPTIONS=use_sigaltstack=0`, because the check sets its own signal stack).
- **QEMU, this build with `nvc_gputest=1`:** login screen. No card, so no test ran.
- **QEMU, faked card, GPU test:** everything right; a card that does nothing; wrong data from the copy and from the program; a killed channel (Xid 13);
  a call that never returns; a hard reset and a panic during the copy, each followed by a boot that skipped the test. The login screen came up after a pass
  and after the timeout; the other failures were not run that long.
- **QEMU, faked card, display, final sources:** the skip rule over five boots, a hard reset, and a panic while the window server's open waits. That panic was
  caught, but in 5 of 5 runs the machine did not restart by itself: the known hang in Apple's SATA driver (DESIGN.md; 6 of 8 before). Five runs cannot tell whether it got
  more frequent. A panic during the GPU test did restart (one run).
- **QEMU, faked card, display, the merge before the GPU test was added** (test build `14290cb7ef2c`): 144 Hz, undo, failure, hang, `nvc_stop`, the window server
  opening before, during and after the start, an open that gives up waiting, a panic on the new surface.
- **Not run on this branch:** 60 Hz, 1 and 12 threads, slow and full disk (they passed on `01723934c806`); a GPU test file that cannot be written and
  `nvc_gputest=2` were tried on the host only.
- **Card (GTX 1650, 21 December, one boot):** `RESULT PASS`, 9 of 9 steps, compute class 0xC5C0, copy class 0xC5B5, doorbell 0xBB0090; the desktop stayed fine.

The FAT32 stick did not mount by itself in macOS, although the collection was linked without the `lifs` shim. Its first partition has the EFI type, which macOS does not
normally mount on its own. `diskutil mount` has not been tried, so whether the relink fixed mounting is still open on the PC.

Not taken then, in since the merge of `main`: destinal's `763598fe` and `3f64c21b` (large RM buffers in one piece, against running out of kernel mapping entries). They apply cleanly,
but they change the early start, which has worked in every boot on this card. Take them if a panic about mapping entries ever shows up.

Decided on 21 December 2026: those two stay out unless such a panic appears. (Since 22 December they are in with the merge of `main`, m1guelkx's decision, so the early start
has a part that no boot on this card has seen.) This branch merges only when m1guelkx has said yes and destinal's open conditions for the GPU interface are settled. After the two boots, the test collection is linked once more without the
`com.apple.iokit.IOHIDFamily` override (`main` dropped it in #173), once keyboard and mouse have been seen working without it in QEMU. **That boot has passed: no collection has the
override from now on.**

### On the card, 21 December 2026 (22 December UTC): the relink and the second GPU test

Both collections are linked without the IOHIDFamily override. m1guelkx booted each once.

- `a5ccea33a663`: desktop, lit at 7.644 s, keyboard and mouse work, also after replugging.
- `0115a4f4c01d` with `nvc_gputest=3 nvc_gputest_fault=1`: `RESULT PASS  11 of 11 steps`.

| Step | Result on the GTX 1650 |
|---|---|
| 3D clear | right, 889 us |
| Full ring | full at 512 |
| Two channels | 87 us |
| Large copies | 2571 MB/s in, 2570 inside video memory, 2573 out |
| First test again | 100 rounds, video memory +0 KiB |
| Fault | Xid 31 in 2146 us, a new channel works |
| Not empty | new video memory 0, freed and taken again 0 of 16777216 words: **RM cleared what was freed**, so nothing was left for the next program |

`f139e9364ada`, the build before with the same GPU test, was not booted and need not be. The GPU test does not go through the user client.

### On the card, 22 December 2026: agpu-smoke, and a panic

Build `0115a4f4c01d` without the override (SHA-256 `46ada2fc…`), normal boot line, two boots by m1guelkx.

1. **First boot: panic 42.7 s after the start**, while m1guelkx typed in Terminal; nothing was plugged in or out. `wait_while_equals32` gave up after 251688420 ticks (limit 251658240,
   70 ms), value 0x00010000, `@locks.c`, pid 643 `corespotlightd`, CPU 6, in `task_restartable_ranges_synchronize`. The driver had been up since 6.8 s; its last line was `rm control 0x730288` at 8.498 s.
2. **Second boot, the same file and line: fine.** `agpu-smoke` as root: basics 46 of 46, limits 44 of 44, speed 38 of 38. `race` and `fault` not run.

**The panic** is summythq/anathema#430, with what was found. In short: for 70 ms one CPU, on which another thread of `corespotlightd` was, didn't finish an interrupt that the kernel had sent it. None of NVClean's
threads can have been on that CPU; NVClean never switches interrupts off, handled no GPU interrupt, wrote nothing and printed nothing in the 34 s before. That is from the sources, not measured, and the cause is
unknown. The PC's BIOS is 5.17 of August 2024, and Windows shows a working TPM 2.0, so AMD's firmware TPM is probably on: it stays a suspect, no more. The limit (`lock_panic_timeout`) was left alone: a higher one would hide a CPU that takes no interrupts, and would slow down the report of a real deadlock. If it comes back: the whole
screen as a photo, then the same line with `nvc=0`.

Its yellow line said "while the NVIDIA card was starting", though the start had long finished. It now says for how many seconds the start had been over (`panic_watch_over` in `src/kext/panic.cpp`). Tested in QEMU with a
faked card, a panic during the start and one 20 s after it (that text was read from video memory: the faked start has no surface it could show on). Not in a build for the card yet.

Limits and speeds: README, "agpu-smoke on a card". The copies start at 3055 MB/s and reach 13380 between RAM and card, 49368 inside video memory: the 2570 MB/s of the GPU test were
the clocks of an idle card ([docs/COPY-SPEED.md](docs/COPY-SPEED.md)).

### Back at the login screen after swapping keyboard and mouse: found, not NVClean's

m1guelkx saw it on several boots. In QEMU it happens **without NVClean too** (4 of 4 trials). WindowServer dies first: Anathema's translation runtime (`tools/m27/aot/rt/aot_rt.c`) leaves two
pointers into every translated library behind when macOS unloads it, here the mouse plug-in `IOHIDPointerScrollFilter`.

**The fix is pull request #436** (`agent/aot-keep-loaded`, from `main`): a translated library stays loaded. Its test crashes without it. With the seven HID plug-ins translated again: 0 of 4 trials in QEMU, 48 swaps; the
installed ones on the same day: 2 of 2, both at swap 3. **On the test PC they have been installed since 22 December; swapping keyboard and mouse appears to work there (m1guelkx's words; swaps not counted).** Open: review and merge. The files and a script that installs them, with a backup and a way back, are on the test PC only (they are made from
macOS); install, keep, undo and the automatic way back were tested in QEMU. When a plug-in is unloaded and when not, and the QEMU command line: [docs/USB-REPLUG-CRASH.md](docs/USB-REPLUG-CRASH.md).

### Why copies inside video memory are no faster than over PCIe

They are: 49368 MB/s against 13380, once the card is awake. The GPU test was too short for that. Measured on 22 December: [docs/COPY-SPEED.md](docs/COPY-SPEED.md).

### agpu-smoke, how it was tested before the card

README, "agpu-smoke on a card". New: `--limits`, `--speed`, `--log FILE`, and `tools/run-smoke.sh`. The driver in it is `0115a4f4c01d`, unchanged. Tested on 22 December:

- **Host:** all five checks, clientcheck also with the sanitizers, as Turing and as Blackwell, 58 smoke steps, 60 repeats. A rare failure of clientcheck itself was found on the way: its stand-in for
  IOKit freed a connection that a call was still using. IOKit holds a reference during a call; now the stand-in does too (18 of 32 provoked runs failed before, 0 of 32 after). The driver was not at fault.
- **QEMU, macOS 27.3, a private variant with a faked card: a real program on this branch's user client in macOS for the first time.** From a FAT32 stick, which mounts by itself, and from the disk. Every step passes up to the first
  one that needs a GPU to do something (`EXEC value`), then the limits: 3072 / 3584 MiB of video memory for a 4096 MiB card (512 MiB always left over), 2047 / 4094 MiB of system memory of 8189, 16 channels, 32
  connections, each reached, refused beyond, and given back. **`speed`, `race`, `fault` and the engines have not run in macOS**, only on the host.
- **QEMU, the script:** all parts passing, a part that hangs (killed after its time), a stick that cannot be written, no GPU. All parts passing and the hang with a stand-in program.
- **Card:** 22 December, above. The program was made with `tools/build_smoke.sh` from commit `d546d7f` (SHA-256 `04169774…`). The test PC has two working USB ports, so the files go to its
  disk first (`/Users/Shared`), and keyboard and mouse back in before the test.

### Vulkan

**Vulkan works on the GTX 1650.** 22 December, one boot of `0115a4f4c01d` (lit at 7.619 s): NVK names it `NVIDIA GeForce GTX 1650 (NVK TU116)`, Vulkan 1.4.370, and `nvkprobe` and all seven parts of `nvkwork` pass, each with its
data read back: copy 4/4, sync 5/5, fill 4/4, sparse 5/5, image 5/5, compute 5/5, draw 5/5, no wrong word and no wrong pixel. These are small tests by one program at a time. Not run: `fault`, longer loads, two programs, the conformance cases.

`tools/nvk/build.sh` builds NVK with destinal's port, `nvkprobe`, `nvkwork` and the installer's tarball for macOS on Linux, from pinned public sources and compilers and without Apple's SDK; the same bytes on every machine. `tools/nvk/run.sh` runs them from a FAT32 stick.
Order and details: [docs/VULKAN-TU116.md](docs/VULKAN-TU116.md).

### How those two builds were tested before their boots

**1. The kext that passed (`a5ccea33a663`), linked without the IOHIDFamily override.** Same kext, 45 bytes of the collection differ, the same three unresolved AMFI symbols as
before. QEMU, two boots: login screen, the keyboard types and erases, a USB tablet moves the pointer. A relative USB mouse did not move the pointer, and it did not in the
control boot with the override either, so that is not the relink; on the card a normal mouse works. IOHIDFamily asks the loader's AMFI stand-in for each
program's entitlements; whether the loader on the real stick answers as the one in the test copy does is not known.

**2. The second GPU test, build `f139e9364ada`** (README, "The GPU test"): `nvc_gputest=3`, and `nvc_gputest_fault=1` with it for the fault step. `4` runs it again after a boot
that died in it. Linked with the override, as the collection that passed, so that one boot changes one thing.

- **Host:** hostcheck, synccheck, accelcheck, clientcheck and gputestcheck pass. gputestcheck runs both tests as Turing and as Blackwell; in the second test
  each of 241 RM calls refused and hung once, 26 power cuts, wrong data, refused methods. It also passes with the address and undefined-behaviour sanitizers.
- **QEMU, faked card** (a private test variant of the same sources): all 11 steps pass with the fault step, then the login screen; a hard reset in round 10 to 19 of
  the repeats and one at the bad read, each followed by a boot that skipped the test and named the step; a wrong pixel, a killed channel at the clear (Xid 13) and a
  call that never returns in round 28 each stop the test, and the login screen still comes up. Its speeds mean nothing. Not run there: `nvc_gputest=4`, wrong data or
  a hang in steps 5 to 8, a fault that RM never reports (host only).
- **QEMU, this build with `nvc_gputest=3`:** login screen. No card, so no test ran.

| Collection | Build id | SHA-256 |
|---|---|---|
| without the override | `a5ccea33a663` | `515cf9bca493c87a59186554f13a7dfed8e3fa83eebaef120ac78b17aa90cf4b` |
| second GPU test | `f139e9364ada` (sources of commit `2795169`) | `97a40ad0385ebe8415b8d8b02fcb47da09a86d09fbb91cb9e5d74f57592c6971` |

**3. The user client made safe to have in the driver, build `0115a4f4c01d`** (commit `884a5a2`; README, "Before anyone else runs it"). Root and WindowServer only, limits, a channel
held while EXEC uses it, and three more faults found by reading. The GPU test in it is the one of `f139e9364ada`, unchanged; it does not go through the user client, so
**a boot with it shows that nothing else broke, not that the user client works on Turing.**

- **Host:** all five checks, clientcheck also with the sanitizers, as Turing and as Blackwell. `agpu-smoke` runs in it through the real user client, 52 steps with the
  new `--race`. The tests were also run against the driver from before: channel, binding hole, rings and chains of transfers fail there, and mapping while closing in 5 of 12 runs (a race; 0 of 12 now). Each limit, the access rule and
  the accounting were taken out one at a time, and the test for it failed each time. The report on a wait that timed out was already safe against `CHANNEL_FREE`.
- **QEMU, a faked card behind the real user client in the real kernel** (private variant, called from kernel threads, because no program can be added to the test volume):
  two boots, 220 checks each, all passed: who may open (WindowServer's real task and user), each limit for one program and in total, a buffer that is closed while mapped, transfer chains
  of 5000 on a 16 KiB stack, channels, buffers and sync objects freed while four threads use them (3 s each, about 16,000 objects), the report on hung channels while they are
  freed, 40 connections closed under calls. Nothing was left over. The same test with the channel hold taken out panicked the kernel in the channel race. Not shown there: a console
  user who is logged in (then only with `nvc_gpuclient=1`), because nobody is logged in on the test volume (host only).
- **QEMU, faked card, `nvc_gputest=3` with the fault step:** 11 of 11 steps, then the login screen. The failure cases (resets, wrong data, a hang) were not repeated; the test and the record are unchanged since `f139e9364ada`.
- **QEMU, this build:** login screen with either collection; without the override the keyboard types and erases and a USB tablet moves the pointer.

| Collection | SHA-256 | For |
|---|---|---|
| without the override | `46ada2fc0f3133a16ccfa949e0a66c88b443306e5b4377007c87a2998f280007` | if the relink (1.) passes on the card |
| with it | `5b4d9bab96c39475944200c3f96a12fe69c8e2cc8b4ffc736d644125197cc5a9` | if it does not |

Known gaps: nothing is kept back for WindowServer within the totals; RM's own memory for a channel or a connection is only bounded by their number; class numbers and page kinds
go to RM as the program gave them. `tools/build_smoke.sh` makes `agpu-smoke` for macOS and needs `ld64.lld`.

Next step after that: the user client on the card. Done on 22 December, without `--race` and `--fault` (above).

## The display, in detail

| | |
|---|---|
| PC | Ryzen 5 5500, BIOSTAR A520MHP, 32 GB, Above 4G Decoding on |
| Card | GTX 1650, `10de:2188` (TU116), DisplayPort, Samsung Odyssey G30B |
| System | 27.3 build 26C5056a (the release candidate, not 26C62), Darwin 27.3.0, 12 threads |
| Build ids | `8487728b4d03`: the `src/`, `build/` and `build.sh` in the commit that added this file. `adcb408f3ee3`: commit `ee655af` |
| Boot line | the usual one, with `npci=0x3000 dart=0` and no `nvc_*` arguments |

From the record of the first boot (seconds since the driver loaded):

```
build 8487728b4d03
result ok
stage display up
13.813 display: monitor 0x400 on head 0, EDID 256 bytes
13.839 display: preferred mode 1920x1080, 143.981 Hz, 346500 kHz pixel clock, connector DP
13.858 display: surface memory allocated: 8323072 bytes, pitch 7680, compressible 0
13.902 display: 4 of 4 test writes read back
15.028 display: lit 1920x1080 on head 0, surface 0xc0480000 pitch 7680 (8255 ms)
15.031 display steps: 572 taken, 0 ms of pauses, at least 5944 bytes of stack never used
```

The history line of the second, a warm boot:

```
adcb408f3ee3 2026-12-20 18:31:50 ok  lit 15.733 s  1920x1080@143.981  log 9152 ms | display up | before: software, CF9=6
```

| Build | Writes waited for | Drive flushes among them |
|---|---|---|
| `8487728b4d03` | 1642, 8956 ms | 1554, 6949 ms, 0 failed |
| `adcb408f3ee3` | 1665, 9154 ms | 1555, 7878 ms, 0 failed |

So about 58% of the time until the picture was waiting for the driver's own log.

Photos of the first boot show the desktop, Dock, Terminal, and System Settings > Displays with "Odyssey G30B" and "1080p (Default)".

### What has not been shown

- **Reliability.** A few boots on one card, one of them cold. No long series of boots, no long session.
- **Any other card**, including other Turing cards. Any other PC. HDMI. 26C62.
- **The failure paths on real hardware:** undoing a failed mode set, the time limit, `nvc_60hz=1`, and the panic
  screen. They were tested in QEMU only, with the GPU faked. QEMU has no NVIDIA card.
- The final build passed a 60 Hz boot and a boot to the login screen in QEMU. The rest of the QEMU tests were not
  repeated on it; the panic, 144 Hz and undo tests passed on the build just before it.
- `cpus=1`, several monitors, hot-plug, changing the mode, sleep and wake.

There is **no graphics acceleration**. WindowServer draws in software.

### New in `adcb408f3ee3` (20 December 2026)

A boot history
(`/private/var/db/nvclean.history`), no more waiting for a disk that is too slow, a faster start without waiting for the log
(`nvc_sync=0`), fixes for the order of the GPU start and the window server's open, a safe order for ending a failed start, and
stack numbers for every kind of thread. All QEMU tests listed above as not repeated have passed, on `8487728b4d03` and on the
new sources, with 1, 4 and 12 threads. [docs/DISPLAY-CHANGES.md](docs/DISPLAY-CHANGES.md) is a design for hot-plug, mode
changes, sleep and wake. On the card only the normal start has run; the rest of this list is tested in QEMU only.

### New in `01723934c806` (20 December 2026; on the card it lit at 7.9 s)

- **The start no longer waits for its log.** Only a new stage is waited for; a separate thread writes the rest. In QEMU the
  waiting fell from 1.2-2.5 s to 0.1-0.8 s. On the test PC, where it was 9.2 s, the picture came after 7.9 s instead of 15.7 s.
  A hard reset in QEMU lost the last 4 of 300 lines traced 1 ms apart, and never the stage. `nvc_sync=1` brings the
  full logging back.
- A panic's screen shows the stage and the last twelve trace lines from memory.
- After two unfinished boots the card is left alone for one boot, not for good.
- A full, missing or damaged record or history never stops the start.

All of the QEMU tests ran on these sources: 144 and 60 Hz, undo, failure, hang, panic, hard reset, slow and full disk, the skip
rule, the window server opening before, during and after the start, and 1, 4 and 12 threads.

## Blackwell (run in a VM only, without the display)

On an RTX 5060 Ti passed through to a macOS 27.3 VM, GSP starts and the GPU user client's smoke test has passed once (copy engine
only); the display has **not run** ([docs/VFIO-TESTPLAN.md](docs/VFIO-TESTPLAN.md)). What Blackwell support adds, all from NVIDIA's
open modules 620.70.06 (details in [docs/DESIGN.md](docs/DESIGN.md), "Card families" and "Large BAR1"):

- GB20x cards are told by `PMC_BOOT_42` (Turing still by device ID). They use `gsp_ga10x.bin` + `ucodes_ga10x.bin`,
  pinned by SHA-256, read from `/private/var/db/nvclean/` because they do not fit in the kext collection (README).
- RM boots GSP through FSP on Blackwell (`kgspBootstrap_GH100`); nothing in the OS layer changes for it.
- The registers the driver touches itself have a Blackwell table: BAR1 bind at 0xB80F60/64, PRAMIN window at 0x10FD40,
  page-table format 3. Turing's table is the old values, checked by `tools/hostcheck.c`.
- Large BAR1: RM is limited to the first 256 MB of a larger BAR1, with static BAR1 off; the CPU-reachable part of BAR1
  is worked out from the root port window and the address width. `nvc_bar1mb` changes it.
- Other Ampere chips and Ada use the same firmware and Turing's registers: refused unless `nvc_untested=1`. Ada is a family of its own (`NVC_FAMILY_AD10X`), never run on a card.

- `nvc_mock=1`: a test hook for a mock NVIDIA device in QEMU (no GSP, no display engine). NVIDIA's code is not run;
  NVClean's own BAR1 test (every power of two up to the BAR size, read back and through PRAMIN) and a display start at
  the boot mode with the real hand-over run instead, as numbered steps (`nvc_pause`, `nvc_stop`), with
  `nvc_mock_fail=` / `nvc_mock_hang=` (stages `start`, `bar1test`, `surface`, `pattern`, `modeset`). Off by default.
- Found with the mock: macOS 27.3's PCI configurator gives a BAR1 of 2 GiB or more an unusable address, so NVClean
  leaves the card alone. Large resizable BARs may need the loader to shrink BAR1 to 256 MiB before macOS starts
  (BLACKWELL-TESTS.md); until then, resizable BAR off.

Test plan for the first card: [docs/BLACKWELL-TESTS.md](docs/BLACKWELL-TESTS.md).

Smoke test for a GTX 1650 (TU116) before anything of this branch merges: [docs/TU116-SMOKE.md](docs/TU116-SMOKE.md).

### Provenance: notes from a team that read another driver were used

This branch and destinal's later NVClean branches **did use** facts-only notes (nv-cleanroom/spec 01-04 on destinal's
side) written by a separate team that had read NullMoth's driver. No code, names or structure of that driver are in
NVClean, and nobody who wrote NVClean code read it; but the notes did inform facts and some design choices, and they
were released to the writers before NVClean's owner had agreed to such notes. The conditions agreed on hub #1833:

1. Every fact taken from the notes names the line in NVIDIA's open modules 620.70.06 (or another public source) that
   confirms it; that is the source of record. Facts without one are removed. For this branch:
   [docs/SOURCES.md](docs/SOURCES.md).
2. Every design choice the notes influenced is listed for review: [docs/NOTES-INFLUENCE.md](docs/NOTES-INFLUENCE.md).
3. This section, and the README, say so.
4. `4033433` on `agent/nvclean` (build `8487728b4d03`) stays as it is; nothing here rewrites it.
5. Nothing merges into `agent/nvclean` until that exact build has booted to the desktop on the GTX 1650 again.

## What you need

| You have | You can |
|---|---|
| GTX 16 or RTX 20 (Turing) | Run it as it is. Only the GTX 1650 is tested |
| RTX 30, 40 or 50 | Not run it yet: the driver refuses the card. Adding it is a task below |
| No NVIDIA card | Work on the user-space interface design, port NVK, review, or test in QEMU that a boot still works |

Also: a PC that already boots Anathema 27.3, a USB stick, and Linux (Debian or WSL) to build. No Mac is needed.

## The clean-room rule

This driver is MIT. NullMoth's driver is under PolyForm Noncommercial: none of its code, names or structure may come
in. Nobody who wrote NVClean code has read it, but facts-only notes from a team that had read it were used on
destinal's branches (see "Provenance" above); each such fact now has a public source of record.
**If you have read NullMoth's source, please don't write code here.** You can still test and report. Don't copy its code,
names or details into issues, commits or prompts for an AI agent.

**No hub (m1guelkx, 22 December 2026).** Whoever writes code here, person or AI agent, doesn't read the Anathema hub, not directly and not through a helper: others discuss NullMoth there. The facts-only notes
(`nv-cleanroom/spec`) and anything else that comes from NullMoth stay closed too. This goes before the line in AGENTS.md that says to search and post on the hub. If something from there is needed, ask m1guelkx, who has it
looked up. One post was read before this rule, at m1guelkx's request, through a helper of the agent on this branch: #2096, on Metal on a card without outputs. It had nothing about NullMoth in it. The helper also got a list of
unrelated mentions, and didn't pass their text on.

Allowed sources: NVIDIA's open kernel modules (MIT), Mesa's NVK and nouveau, Apple's open source (xnu, IOGraphics),
MacKernelSDK, this repository, and your own test results. [docs/DESCRIPTION.md](docs/DESCRIPTION.md) is the brief the
driver was written from. Its section 7 is about the first author's own setup.

Never commit NVIDIA's firmware, a built kext or a kext collection. `build.sh` downloads the firmware and checks it.
A build that is given to anyone else is made with `NVC_NO_FIRMWARE=1` (no firmware inside; the driver reads it from
`/private/var/db/nvclean/`, see README and THIRD_PARTY.md). This is a proposal to m1guelkx, whose driver this is.

## Build

In Debian or another Linux, from the repository root:

```
cargo build --release -p anathema-kextld
ANATHEMA_KEXTLD=$PWD/target/release/anathema-kextld tools/m27/kext/NVClean/build.sh
```

The result is `~/nvw/NVClean.kext`. It contains NVIDIA's firmware, so don't upload it. The build id is a hash of the
sources: an unchanged checkout must give the id under "New in" above, the newest one.

## Put it in a kext collection

macOS here loads no kext from disk: the kext must be linked into `xkc.bin`.

`anathema-core` **does not know NVClean yet.** The tested collection was linked with a private hook on an older `main`.
The equivalent on today's `main` should be:

1. Add `("NVClean.kext", "net.summyt.anathema.nvclean")` to `OPTIONAL_KEXTS` in `crates/anathema-core/src/kc.rs`, and
   raise the array length and `LINK_REV`.
2. Put `NVClean.kext` in the assets folder and run the kernel step.

**This has not been tried on current `main`.** Check these:

- The tested collection had `AnathemaACPIPlatform` from `cf41a522` (#165) or it would not have worked: without it macOS
  puts the card's BAR3 on PCI configuration space. #165 is in `main`.
- The link reports no new unresolved symbols compared with the same collection without NVClean.
- The collection ends below `0x6000000` in memory (it loads at `0x2000000`). The tested one ended at `0x44ee040`.
- `tools/kc_nosyms.py` was needed on the older linker. The linker in `main` now empties every kext's symbol table itself.
- An older linker must not give `com.apple.filesystems.lifs` the entitlement shim (fixed on `main` in `19958879`): FAT32 volumes then don't mount.
  Seen in QEMU with a FAT32 volume on a SATA disk: it mounts without the override and doesn't with it.

## Boot it safely

1. Boot the collection in QEMU first. That only proves the driver doesn't break a boot.
2. On the PC, put it on the stick as `\anathema\xkc-try.bin` with `\anathema\xargs-try.txt`. The loader uses them for one
   boot, then goes back to your working setup. See [docs/boot-report.md](../../../../docs/boot-report.md).
3. Film the screen. It stands still while the card starts: about 11 seconds in the first working boot, at most about 100.
4. Read the record afterwards, also after a crash:

```
cat /private/var/db/nvclean.history
grep -E "^(build|result|stage)|display" /private/var/db/nvclean.state
tail -40 /private/var/db/nvclean.state
```

`result running` means that boot died during the start, and the last line is the step it died in. If another boot with
this driver came after it, read `nvclean.prev.state`. `nvc=0` turns the driver off. [README.md](README.md) lists every
boot argument.

Use a test installation. A crash can damage the file system.

## What went wrong on the way

Each of these cost at least one boot, so check them first if you see something similar.

| Symptom | Cause | Fix |
|---|---|---|
| GSP starts, then WindowServer crash loop or a reset | macOS put BAR3 on PCI configuration space (MCFG) | `AnathemaACPIPlatform` with #165. The driver checks this and refuses. Moving a BAR in the driver hung or reset the PC |
| Every BAR1 access reads `0xbad0acXX`, frozen screen | The console drew into BAR1 while RM switched it to virtual mode | Nothing may draw from before `rm_init_adapter` until the new surface is lit |
| Silent restart at RM control `0x801e01` | `rm_init_dynamic_power_management` was never called, so a mutex was null | Call it after `rm_init_private_state` |
| Silent restart after `rm alloc 0x40` | `NvKmsKapiAllocateMemoryParams.compressible` was null, and NVIDIA writes through it | Fill in every request as nvidia-drm does. Zero is not always a default |
| Panic about a second after the new screen (QEMU) | The console moved to a wider screen before its old buffers were freed | Release the console first, then move it |
| Panic looks like a hardware reset | Nothing is drawn during the start | `panic.cpp` draws the panic log itself (seen in QEMU only) |

[docs/DESIGN.md](docs/DESIGN.md) explains the design and the reasons in detail.

## What to do next

**Needs a Turing card**

1. Use it every day, with warm and cold starts, and report `/private/var/db/nvclean.history`.
2. Try other Turing cards, HDMI, other resolutions and `nvc_60hz=1`.
3. Test a forced failure on a real card: `nvc_stop=N` should bring the boot screen back.
4. Make it robust: monitor hot-plug, mode changes, sleep and wake.

**Needs an RTX 30, 40 or 50**

5. Add the card family: its GSP firmware from the same NVIDIA package (pinned by SHA-256), the family checks in
   `fb.cpp` and `nv.c`, and the Turing registers that `check.c`, `gpu.c` and `panic.cpp` touch directly. On one PC with an
   RTX 30 card, CPU writes far into a large BAR1 were lost. The driver detects that but has no fix.

**Needs no NVIDIA card to start**

6. Add NVClean to `anathema-core` as described above, off by default.
7. Vulkan: the interface and NVK's port exist ("Vulkan" above). Next are its first run on a Turing card, then a loader and a place on
   the disk for the driver, then showing pictures. Metal would sit on top of Vulkan.

**Don't publish an accelerator until a Metal driver stands behind it.** WindowServer aborts at start if the framebuffer
claims one and Metal can't create a device.

## Security notes

- The driver runs NVIDIA's signed firmware on the card, and the card can read and write system memory. The tested boot
  line has `dart=0`, so no IOMMU limits it.
- The kext is linked into the collection, so macOS checks no signature on it, as with every Anathema kext.
- It writes text files as the kernel, `/private/var/db/nvclean.state`, `nvclean.prev.state` and `nvclean.history`, readable
  by every user. The first two hold PCI addresses, register values and kernel addresses. Read it before you post it.
- It relaxes no signature, entitlement, sandbox or quarantine check.
