# Hot-plug, mode changes, sleep and wake: a design

Written before the code, except for the last section. It comes from reading NVIDIA's open kernel modules 620.70.06 and Apple's published
IOFramebuffer.cpp. Each section marks what those sources say, what is our choice, and what is a **guess** that only a test
can settle. macOS 27.3's own IOGraphics may differ from the published source.

Order of work: hot-plug events first (least risk, no picture is taken down), then mode changes, then sleep and wake.

## What all three need first

1. **A display thread.** Today one thread starts the card and ends. Later work needs a thread that lives on and takes one
   request at a time: event, mode, sleep, wake. NVKMS calls us back with its lock held, and IOFramebuffer calls us under its
   own gate, so neither may do the work in place.
2. **One record of the screen's state** in nvos: connected, EDID, mode, surface, lit or dark. The kext side copies it under
   a lock. Today `Mode` is written once, before anyone reads it.
3. **The time limit and the step log for each request**, not only for the start. A request that hangs must not leave a black
   screen without a way out; see "When it fails".
4. **The record file open for longer.** It closes 120 s after the start. Later requests need it again, with few drive flushes.

## Monitor hot-plug

*From the sources.* The resource manager reports NV2080_NOTIFIERS_HOTPLUG and, for short DisplayPort pulses,
NV2080_NOTIFIERS_DP_IRQ. NVKMS registers for both and defers the work to its own timers. It handles the DisplayPort link
itself and then tells its clients DPY_CHANGED, or DYNAMIC_DPY_CONNECTED for a monitor behind a hub. A KAPI client gets them
only after `declareEventInterest`; NVClean passes a callback but never declares an interest, so today it hears nothing.
The state behind the event is read with `getDynamicDisplayInfo`.

On Apple's side the driver calls the handler it got through `registerForInterruptType(kIOFBConnectInterruptType)`.
IOFramebuffer then counts a change and tells the window server. `processConnectChange` asks us for `kConnectionChanged`,
then, through `updateOnline`, whether the connection is enabled, and reads the EDID again. NVClean uses that same handler
once already, when the native mode is lit.

*Design.*
- Declare interest in DPY_CHANGED and DYNAMIC_DPY_CONNECTED once the screen is lit, not before.
- The callback only queues a request. The display thread waits 500 ms for the line to settle, then reads the state.
- **Unplugged:** keep the head and surface running and change nothing for macOS for 5 s. A monitor that is switched off often
  looks unplugged, and a Mac without any online screen is a state we have never tested.
- **Back, same EDID:** set the same mode again, because a DisplayPort link has to be trained again, and report nothing.
- **Back, other EDID:** choose the mode as at the start, light it, then call Apple's handler.
- A second monitor is out of scope: one framebuffer, one head.

*Guess:* that the picture does not come back by itself on the same monitor. NVKMS may retrain the link on its own.

## Mode changes

*From the sources.* `doSetDisplayMode` runs `suspend(true)`, which stops the cursor, takes the console off the screen and
sends DisplayModeWillChange. It then calls our `setDisplayMode`, and `suspend(false)` reads size, pitch and aperture again.
On NVIDIA's side `applyModeSetConfig` with `commit` 0 checks a configuration without applying it, and `validateDisplayMode`
checks one timing.

*Design.*
- List the modes NVKMS validates for the monitor, with one number for each, at most 32. Numbers are never used again for
  another mode while the machine runs. Today's two numbers (boot screen, native) stay as they are.
- Allocate **one surface, large enough for the largest mode**, and keep it for good. Each mode uses the start of it with its
  own pitch. The aperture's address then never moves, and a mapping that someone still holds never points at freed memory.
- `setDisplayMode`: check with `commit` 0; clear the surface; apply; on failure apply the old mode again and return an error.
  It waits for the display thread, at most 10 s.
- The text console needs the new size as well, for panics. Use the order that fixed the tab-stop overrun: release first,
  then hand over the new screen.
- Start with refresh rates at one resolution. They need no new size and no new mapping.

*Guess:* that the window server of 27.3 maps the framebuffer again after the change. The published code sends the
notification; whether a software-rendering window server acts on it is unknown.

## Sleep and wake

*From the sources.* Linux suspends NVKMS first and the resource manager second, and resumes in the opposite order.
`nvKmsSuspend` shuts all heads down, with a comment that DisplayPort training fails after a resume otherwise, skips the
console restore and frees the core channel. `rm_power_management(STANDBY)` turns the interrupts off, saves video memory to
system memory, and unloads the GSP firmware with data for its return; RESUME boots the GSP again and restores memory.
`nvKmsResume` allocates the core channel and restores the output routing, and lights a head only as a console restore when
nobody owns the display. **The owner has to set its mode again.**

IOFramebuffer's `setPowerState` hands the change to a worker thread, which calls our `setAttribute(kIOPowerAttribute)`
with the new state and expects it done on return. macOS cannot be told no there: a card that can't be suspended at that
point is lost at the wake. What needs memory is therefore done earlier, when macOS says that it is about to sleep.

*What is built* (boot argument `nvc_sleep`; the first message of a start says which one is on):

| value | what happens | desktop drawn by |
|---|---|---|
| none, 0 | **the default.** The power states carry `kIOPMPreventSystemSleep`: the PC does not sleep, and the menu's Sleep is grey | either |
| 1 | the card is stopped before the sleep and started as at boot after it (`src/kext/cardsleep.h`). Everything in video memory and every program's work on the card is gone, so only without Metal | the processor (`nvc_accel=0`) |
| 2 | NVIDIA's own way, below: the resource manager, the programs' objects and their video memory stay (`src/nvos/pm.c`) | either |

The order of `nvc_sleep=2`, and back in reverse:
1. The gate shuts: nothing new reaches the card, programs wait at the driver's door (`src/nvos/cardgate.h`).
2. Work under way gets 1.5 s to end. A job that hangs does not hold the sleep up; the next step stops its channel.
3. `rm_stop_user_channels`, then `nvKmsSuspend`, then `rm_power_management(STANDBY)`, which copies the used video memory
   into memory reserved at step 0 (macOS's announcement of the sleep).
4. Waking: does the card answer at all? Then RESUME, `nvKmsResume`, every screen's own mode on its own surface, channels on,
   gate open.

A card that does not come back is lost for this start: programs get "device lost". If the card drew the desktop, the PC
restarts and the next start draws without it (`anxcardrestart=0` turns that off); if the processor drew it, the screen
stays dark and the machine runs on, also through further sleeps.

*Tried so far:* host checks of the order, the gate and every failing step (`tools/pmcheck`, `tools/gatecheck`,
`tools/sleepcheck`), and the simulated card in macOS 27.3. **The simulated card runs none of NVIDIA's code: STANDBY,
RESUME and Metal after a wake have not run on any card.** A virtual machine's sleep with a real card shows them, but QEMU
only resets the card at the wake and does not take its power away, and no real firmware is involved.

*When the default may change to 2:* ten sleeps in a row with a program at work on a real card in a virtual machine, and
then ten in a row on a real PC with the boot argument. Until then it stays "refused".

Not planned: hibernation, where the firmware lights its own screen before we return, and turning the card off at run time.

*Guesses:* that the GSP's return works from our start; that a real PC's firmware leaves the BARs where they were.

## When it fails

There is no boot screen to go back to once the desktop runs. So, in this order: apply the last mode that worked; if that
fails, the first 60 Hz mode of the same size; if that fails, free the device as the undo of the start does, which makes
NVKMS restore the console at the boot mode, and give that surface to macOS as a mode change. After a wake, the last resort is
a restart by our panic handler, with the reason in the record: a clean restart is better than a black screen that still runs.

## What QEMU can and cannot show

QEMU can run everything on our side: the display thread, its queue and time limit, Apple's connection and mode change paths
with a real window server, the failure order, and the NVKMS part up to the calls the fake card answers. It cannot show link
training, the GSP's suspend and return, the saving of video memory, or S3 on this board. Those need the GTX 1650.

## Decided by m1guelkx (20 December 2026)

- Screen off is enough for now: step 1 of sleep and wake. No real sleep; `kIOPMPreventSystemSleep` stays.
- An unplugged monitor is not reported to macOS as gone for now. The screen is kept.

## Another monitor while macOS runs (written 28 December 2026)

macOS learns of the new list only some seconds after the swap, longer when a second swap falls into the first one's fade. Until then it asks about the
numbers of the monitor before, and WindowServer aborts over a refusal (CoreDisplay, MPRebuildDevice). So the driver keeps every number with its size
and timing and goes on answering questions about it (`modes_past`); it is not in the list any more, and choosing it is refused.

What `next_mode` in src/nvos/kms.c does; tested with tools/swapsim.c and, in macOS, on made-up monitors (`nvc_mock=1 nvc_mock_swap=1`), on no real card yet.

- The memory for the picture is 4K large from the start (3840x2160, 32 MB), whatever is plugged in, and macOS is told all of it at once: it asks only once.
- **The same monitor again** (sum of its EDID): the size and rate it had.
- **Another one:** the size chosen for it earlier in this run (the last eight monitors), else its own native size and rate. macOS gets the connection
  event and reads the EDID and the mode list again. Over restarts macOS itself keeps the choice, by the EDID.
- **Larger than 4K:** the largest of its modes that fits; if that is smaller than what is shown now, the present size, scaled.
- **An EDID that is missing or broken:** the present size, scaled. The driver asks again every two seconds, 15 times, in case it is only slow.
- **A mode that fails twice:** the present size, scaled, so a monitor never stays dark because of the size chosen here.
