# Why every copy in the GPU test on the GTX 1650 ran at 2570 MB/s

**Answered on the card, 22 December 2026: the clocks.** The card was idle, and the test was over before it woke up. `agpu-smoke --speed` (build `0115a4f4c01d`, one boot) keeps each kind
of work going for 1.5 s:

| Work | MB/s |
|---|---|
| RAM to video memory, first, from idle | 3055, then 11858, 13380, 13380, 13380; 11316 on average |
| Inside video memory | 49368 |
| Video memory to RAM | 13171 |
| 3D clear | 71375 |
| RAM to video memory, again at the end | 13374 |

- The first copy starts near the GPU test's 2570 MB/s and is more than four times as fast within the 1.5 s. The card raises its clocks by itself once it has work; NVClean asks for nothing.
- Awake, the same copy engine moves 49 GB/s inside video memory. So it was never the limit, and it needs no second look at how many units it has.
- 13.4 GB/s between RAM and the card is about what PCIe 3.0 x16 gives in practice (15.75 GB/s before the protocol's own share). There PCIe is the limit now.
- What stays true: short work on an idle card is slow. `NV2080_CTRL_CMD_PERF_BOOST` could shorten that, if it ever shows in a real program.
- Not read: the clocks themselves. That they rose is concluded from the speeds.

What follows was written before that boot. Its guess about the clocks was right; the one about the engine as a second cause was not.

## Written before the measurement

`nvc_gputest=3` copied 64 MiB each way on 21 December 2026: 2571 MB/s from system to video memory, 2570 inside video memory, 2573 back. A copy
inside video memory should be far faster than one over PCIe. It isn't. The likely reason: **neither memory nor PCIe was the limit, but the one copy engine all three
used, probably at idle clocks.** How much is the engine and how much its clock is not measured yet; `agpu-smoke --speed` does that.

## What is certain, from public sources

1. **All three copies ran on the same logical copy engine**, the graphics queue's partner ("GRCE"), because the test's channel is a graphics channel
   (`src/nvos/accel.c` asks RM for the partner). Behind a logical engine are one or more physical units (PCE); their number sets the speed at a given clock.
   **How many this one has on a TU116 is not known.** In RM's table for Turing (`nvLinkCeAutoConfigTable_TU102`, `kernel_ce_tu102.c` in open-gpu-kernel-modules 620.70.06)
   the graphics partners share engines with one unit in the default entry, and one or two in the others. But RM applies that table only to cards with NVLink; a TU116 has none and keeps what its
   firmware set up. RM can be asked: `NV2080_CTRL_CMD_CE_GET_CE_PCE_MASK`.
2. **The driver never asks for higher clocks, and the test is short.** Each direction took about 25 ms. An idle GeForce runs at low clocks and is raised by
   its firmware when it sees load. NVIDIA has a call for programs that can't wait for that, `NV2080_CTRL_CMD_PERF_BOOST` (`ctrl2080perf.h`: "boost P-State up one
   level or to the highest for a limited duration"). NVClean doesn't use it.
3. **The test's own overhead is small.** It sends 16 MiB a push, four copies of 4 MiB, timed from the doorbell to the completion as the CPU sees it: about 6.5 ms. On the same card
   two channels passed a value back and forth four times in 87 us, so starting and ending a push costs a percent or two of that.

## What it is not

- **Not PCIe.** The copy that never leaves the card has the same speed.
- **Not video memory.** A copy reads and writes, so 2570 MB/s is about 5 GB/s of traffic. That alone is unlikely to be the limit, and then a copy over PCIe, which uses video memory only once, would be faster than one inside it.
- **Not the CPU.** It only writes a few commands and waits.

## What was still open, and how the boot was to settle it

`agpu-smoke --speed` (part `speed` of `tools/run-smoke.sh`) keeps the card busy for 1.5 s with each kind of work, always with the next push queued, and prints the
speed of the first push and then six values over time. Before the first and the last kind it waits 3 s, so that the card can go back to idle.

| It shows | Then |
|---|---|
| copies start near 2500 MB/s and rise within the 1.5 s | the clocks were the cause: the test was over before the card woke up |
| copies stay near 2500, the 3D clear rises | the clocks do rise, and the copy engine is the limit. Ask RM how many units it has |
| nothing rises, and the clear is slow too (a few GB/s) | the card stays at idle clocks. Then NVClean has to ask for more: first read `NV2080_CTRL_CMD_PERF_GET_CURRENT_PSTATE`, then try `PERF_BOOST` |

The clear is in there because it uses the graphics part and video memory, not the copy engine.

## What would make copies faster

- **A channel on a copy engine's own queue** (`AGPU_ENGINE_RUNLIST_CE`, in the interface but answered with "unsupported" so far). It lets copies run beside
  graphics, and another engine may have more units.
- **Large copies inside video memory with the 3D or compute engine.** The clear reached 71 GB/s, the copy engine 49.
- **The boost call**, for as long as a program has work queued.

None of this is needed before Vulkan runs. It matters once windows are drawn by the GPU.
