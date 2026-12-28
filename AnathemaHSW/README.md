# AnathemaHSW: the 3D engine of Intel's Haswell graphics (HD 4600)

Status (2026-12-28): runs on a real HD 4600 (8086:0412), from a Linux program through vfio and in macOS 27.3 in a VM with the chip passed through. Not yet tried
natively. On by itself for 8086:0412 only (`../shared/intel_desk.h`), and open to every program of who is logged in (level 3 below): `anhsw=0` turns it off. The other chips need `anhsw=1`.
- One hour of clients in turn from Linux: 726,529 changes of client, no wrong word, no hang, no IOMMU fault.
- macOS: eight programs at once at the same addresses, each adding numbers with the execution units and drawing filled rectangles with the 3D pipeline, all right.

**Who may use it** (`anhswclient=`; without it 3 on 8086:0412, else 0): 1: root, for our own tests. 2: WindowServer's user (88) as well, for test VMs: as user 88 altogether, or as macOS starts WindowServer, with effective user 88, real 0 and saved 0
(`hsw_user.h`). 3: every program of whoever is logged in at the machine, as for our other graphics drivers and as on Linux (the owner's decision of 2026-12-23, once the tests below have passed: this RELAXES the check). WindowServer counts as user 88 for its share of
the engine and of memory, never as root. The log says at start which it is.
**What users should know:** any program that may use the chip can send it instructions that Intel's manual doesn't define and that may hang the PC, on purpose or by a fault; on Linux it is the same.
Batches are copied and checked (below), but nobody looks into shaders: a program can change them at any time.

- `hgt.h`, `hgt.cpp`, `hgt_regs.h`: portable core (bring-up, page tables, ring, change of client, hang detection, reset)
- `hgt_eu.cpp`, `shaders/clear*.asm`: the job that clears what a client leaves in the execution units, shared local memory and URB
- `hgt_parse.cpp`: copies and checks batches; `tests/parse_test.cpp` tests it and fuzzes it
- `AnathemaHSW.cpp`: IOKit side and a self test (`anhswtest=SECONDS`)
- `gpu.cpp`, `accel_hsw.cpp`: the AnathemaGPU user client: NVClean's `gpuclient.cpp` and its helpers on hgt
- `tools/hsw-client.cpp`: test program for it in macOS
- `tests/run.sh`: host tests on the simulated chip (`tests/sim.h`)
- `tests/hgt_vfio.cpp`: the same core from a Linux program on a real chip through vfio; `tests/reglog.py` takes its register log on another PC

## Separate address spaces
Every client has its own page directory, scratch page and register image. One client's work is on the ring at a time. A change:
1. flush, save the old client's registers while its own directory is loaded, wait until the engine is idle;
2. stop the engine, disable the ring, invalidate the TLB, load the new directory, start with an empty ring;
3. clear the execution units, local memory and URB in the kernel's own space: 140 threads that hold a hardware thread each until all are there. One that isn't
   reached has something on it that outlived its job: the engine is reset and the client before is out. The job's commands lie in the GGTT, its data at another
   place each time;
4. restore the new client's registers, let the chip store which directory it uses, and compare: nothing of the client runs before that is right.

## Known gaps
- An odd answer of a register decides nothing: it counts when it comes twice in a row, and none is written back. An engine that doesn't come back from a reset is asked again for 20 s while
  everybody's work waits (5 s while the PC starts, goes to sleep or wakes); only then it is given up. WindowServer must come back well before macOS's own watch ends it. Before (2026-12-26, real chip): 18 odd reads in 6 s, the engine given up, WindowServer without its device, the desktop stood still. `hgt_test`, "odd reads".
- A chip that is silent for a while (every register reads zeros or ones, what is written is lost) costs nobody anything: the time doesn't count for the job on the ring, what never arrived is sent once more, and so are
  lost entries of the address table. After 20 s it is given up. Not covered: a chip that has forgotten its state meanwhile; then the client that had the engine is stopped as before.
- Once in 14 million changes of client the chip named the new directory with bit 0 set (2026-12-23, cause unknown). Nothing runs then: the engine is reset and the client tries once more.
- The engine's clock stays at its fastest non-turbo step while the driver runs, also when idle.
- Interrupts come only through AnathemaFB when it sets modes (`anfb=33`); else the worker looks every millisecond, and every 0.1 ms while jobs wait for the engine.
- A running shader can't be interrupted: whoever waits, waits until the piece of the job that runs has ended ("Long jobs in parts") or until the limit (3 s).
- Surface write fences are off (`AGPU_NO_SURFACE_FENCES`): nobody checks yet that a program has the surface it names. Before the display waits for them, that check is needed.

## Seam with AnathemaFB (same PCI device)
AnathemaFB has the GGTT entries below the length of BAR 2 and the display registers; AnathemaHSW the entries above it, except the first 128, and
the render engine's registers. It never touches 0x44000-0x4403f outside the function it will register with AnathemaFB's
`AnathemaIntelGTInterrupt`, and resets the render engine only, never the whole chip.

## Batches
The kernel copies each batch into memory that only it and the engine reach, checks every command of the copy against a list with exact lengths, and
runs the copy, still without privilege. Anything not on the list, a register outside the list or an address outside the client's 2 GB refuses the whole job
(`AGPU_EINVAL`, the reason in the log). The chip ignores register loads in such a batch, so the copy is cut there and the ring does the load in between.
Copying and checking runs at about 1.3 GB/s for short commands (host), without the driver's lock, and the time counts as the program's.

## Long jobs in parts (2026-12-23)
Nothing on this chip can be stopped inside of a command, so a long job goes on the ring in parts, and between two of them other programs may have the engine. The parser marks the places: behind each dispatch and
behind every 16th draw; a program whose dispatches are known to be tiny (64 pieces or more in 5 ms) gets one behind every 16th only, as a cut costs some 0.2 us. A dispatch of 4,096 groups or more is written as 16 of fewer groups each, one of more than 16,384 as up to 64: the same groups with the same numbers in the same order. If a single piece took longer than 5 ms lately, the
program's dispatches are split in up to 64 for the next half minute, and there is a mark behind each draw.
- A part has as many pieces as took 5 ms the last time, four times as many as the last one at most, and a new program's first part is a single piece. The next part goes on the ring behind it when nobody waits and what is there lasts for less than 4 ms.
- Between two parts of dispatches the ring doesn't wait for the groups of the first one to end: else the units stand empty for that long (7 % of the time with groups of 3 ms). Only when somebody waits, or before a sleep, an unmap or the
  program's end, a small piece of the kernel's own (`shut`) waits for them, and then the engine may go to others.
- For who goes next, and for the limits below, a part counts like a job of its own. The job stays the first one of its program. Before a system sleep, and when memory is taken back, the driver waits for the part and not for the job.
- What a program has set before the cut comes back with its register image. For the compute state that holds only if no flush with "generic media state clear" comes after it, or the next save leaves it out and the next
  dispatch hangs the engine (seen on the chip with the first version, 2026-12-23). So only a new job has that bit, not one that goes on.
- Two things are lost all the same once the program has drawn: descriptors and constants of dispatches. Without them groups did nothing, or the dispatch hung the engine. So behind each cut the parser loads both again before
  the next dispatch or part of one, from the same place, unless the program has done so itself.
- On the chip from Linux (`hgt_vfio midcut`, `midback`, `midbig`, `parts`, 2026-12-23), another program with other values in between or a whole change of program at each cut: eight dispatches with their state said once, also with draws
  in between; a dispatch of up to 262,144 groups in parts behind a draw (100 of 100 right; 0 of 50 before both were loaded again); a draw after a dispatch; jobs of 20 dispatches and 200 draws: 0 wrong, 0 hangs.
- In macOS (2026-12-23/24): 299 cases, textures and 2,204 conformance cases with the same result by name with `anhswcut=1` as without, in the final state; 6,719 and 11,276 more in the state before the ring stopped waiting between parts. (An earlier state without the descriptors hung in 13 depth tests.)
  45 minutes of mixed work: 11.5 million jobs, 1,307 programs killed, 103 endless shaders, 6 system sleeps, no failure.
- What it brings, two starts each of old and new in turn, nobody else on the machine: a desktop's stand-in beside a job of 3 s waits 43 ms at most (before: 2,613 and 2,628), beside three such programs 44 (2,615). It costs a program that is alone 0.7 % with one long dispatch, 0.6 % at most with
  thousands of small ones in a job; single tiny jobs one after another take some 5 % longer (0.17 ms each; not looked into).
- Can't be cut: one huge draw, an indirect dispatch (its numbers aren't known when the batch is read), a group that runs long by itself.
- The manual says that at a new row X begins at 0 and not at its starting number, and Y likewise. So Z is split first, Y only where there is one Z, and so on.
- `anhswcut=1` is for tests only: a job stops at every dispatch and draw, each dispatch is split in four, and at each cut the engine goes through a whole change of program with clearing. A state that doesn't survive that shows as a wrong result.

## Jobs that don't end
Looked at in `hgtPump`. Stopped is a job, or a part of a long one, that runs for 3 s, counted from when somebody else began to wait or from when something last went on the ring: that holds for a job and for all that the program
has on the ring together, four jobs at most, since what is there can't be taken back. When nobody waits a job has 10 s. A program that has exited or was killed keeps the same 3 s for the part that runs, 3 s from
then on when nobody waits: one long dispatch can't be interrupted, and ending it takes a reset of the engine (until 0.1.6 that came after 50 or 200 ms, at every exit with such work).
The engine is reset, that client's connection is dead, nobody else had work on the ring.

**Nobody is refused.** Instead each user has an account of the time that others lost to its programs' jobs that were stopped, or that nobody could expect: longer than 100 ms and longer than twice what
the program's long jobs have taken lately. A second of it wears off in half a minute, and it holds 9 s at most. With more than 6 s on it (two jobs stopped at the limit) a job of that user's gets only what could be
expected: 100 ms, or twice what its program's long jobs took. After a stopped job the engine is kept for short jobs for half a second. WindowServer (uid 88) has no account: a job of its own is stopped after 3 s,
and it may connect again at once. When the chip fails and not a job, only the time that this took is counted.
- What a user's other programs notice while its account is over the limit: those with short jobs, or with long ones known from before, nothing. One that nobody knows is stopped if a job of its takes more
  than 100 ms while others wait. That ends 90 s after the last bad job at the latest. A bad program that keeps on can keep it so for its own user, never for another.
- What an attacker can still do: make each picture of the desktop wait for one job of up to 100 ms, as any program may; half of the time with jobs of up to 3 s that end in time; a stop of 3 s now
  and then, 3 % of the time. The figures by strategy: `DESIGN.md` 11 (host simulator).
Before 2026-12-23 programs and users were refused for minutes by a count of points. Sixty programs that hung one after another still took the whole engine, one bad program could keep its user's others out
for as long as it liked, and WindowServer could put itself out.

The limit of 3 s was raised from 0.5 s without progress because of `t1_15_atomics`, a correct test that took 1.9 s: the driver kept atomics out of the level 3 cache. They are on since 2026-12-23, only
after the cache has taken a split with a part for data, and it takes no longer than a trivial test. The 3 s stay all the same: i915 gives 2.5 to 5 s on this chip, a job that is stopped costs its program the
connection, and what a bad program can take in all is bounded by the account and no longer by the limit of one job.
macOS, 2026-12-23: mixed run of 45 minutes with these rules: 1,304 programs killed, 102 endless shaders of one user (73 stopped after 100 ms because of the account), 6 system sleeps; nobody else's job was stopped.
Eight programs that hang at once, each started again at once, for a minute: 248 stops, an honest program of the same user passed. With the rules before these: 50 programs killed and 50 that left while their shader turned for ever: no memory, no GGTT entry and no connection left over.

## Pages that go
An unmap first waits for every job that its program sent before it, on the ring or still waiting, then holds back what comes meanwhile and empties the entries in the same hold of the lock. A shader whose page is gone would
fetch zeros, the illegal opcode, and by the manual that may hang the system. Before 2026-12-23 the entries were emptied first, and a second job on the ring, which begins with an invalidation of its own, ran without its program;
so it did for a moment when only the page beside it was unmapped, because the rest was taken out and mapped again. A signal ends the wait with nothing changed (`AGPU_EBUSY`), a kill drops the program's jobs. Host tests: `open_test code`, `accel_test`.

## A directory that is wrong after the check
The ring stores the directory register before each job and again after it, when all of its threads have ended. Both words are cleared beforehand and waited for. If one isn't the client's own, the job has failed
before anything of it counts: its client is out with everything it had queued, the engine is reset, the units are cleared before the next client, and if the register named another client's directory, that
one is out too, as nobody can trust its memory any more. What remains:
- What the job wrote into another program's memory is written, and what it read is in the reader's memory. That can only be noticed, not undone.
- A register that changes after the first look and changes back before the second goes unnoticed.
- The register is what the chip says it uses. Whether its own copy of the directory is the same, no register tells; the evidence is `hgt_vfio spaces` and the mixed runs, 0 wrong words.
Seen on the chip twice, at the check before the first job (once in 14 and once in 1.9 million changes): bit 0 set beside the right address, nothing had run, and the second time the register itself was right a
moment later. Around a job such a reading is logged with its values and counted; it fails the job only if the address differs or the register still says it when asked. Measured 2026-12-23, two readings a job:

| run | jobs | bit 0 before the job | after it | register right when asked | wrong words |
|---|---|---|---|---|---|
| Linux, `spaces` 90 s | 688,695 | 4 | 13 | 17 of 17 | 0 |
| Linux, `spaces` 150 s | 1,080,165 | 2 | 3 | 5 of 5 | 0 |
| macOS, checks with four sleeps | 1,108,641 | 0 | 11 | 11 of 11 | 0 sums |
| macOS, 45 min mixed run | 6,689,823 | 937 in all; the first 50, which the log keeps: 0 | 50 | 937 of 937 | 0 sums |

We take it for a value read while it changes; what changes there isn't known. Never another bit, never another address. Counted as a fault it would have ended an honest program's connection every ten seconds or so in the two Linux runs.

## What one program may take
A process gets 8 connections, 64 jobs and 9 MB of batch copies at a time, the processes of one user together three quarters of what there is (127 connections, 256
jobs, 48 MB). A submission beyond that waits; if others hold what it lacks, it counts as waiting for the engine. The last quarter of a user's share is for processes that
have nothing yet. That makes it harder, not impossible, for a user's programs to shut out that user's others: 33 processes can hold all of a user's 96 connections (9 of
them take 72, the rest one each); jobs and copies likewise. Other users, WindowServer among them, keep their share. A program that ends doesn't wait for room, however it ends.

Memory for buffers, channels and connections of the user client: a quarter of the PC's memory for a program, half for all, and of each total three quarters for one user's programs together, so that WindowServer, another
user, always finds some.

The engine's time is shared between users first (WindowServer is one of its own), then between a user's processes, so more processes don't get more. Who has used the
least goes next (a change of client counts as time of the one it is made for, or tiny jobs from many connections would cost everybody but their sender); nobody saves up time while idle, and what a user had more than others wears off. A program waits for a job that runs, however long that is (limits above).

A client keeps the engine for 2 ms while others wait, but for 0.2 ms only if WindowServer does. With that a desktop whose picture is 20 jobs, one after the other, keeps 59 pictures a second beside twelve programs
with empty jobs (16 before, simulator). It does not help against jobs of some length: each of the desktop's jobs may have to wait for one of theirs, so 20 jobs a picture beside jobs of 5 ms are 8 pictures (`tiny_test 5 long`).
How many jobs WindowServer sends for a picture, and how soon after each other, the log says once a minute.

After a job, or a part of one, of more than 16 ms the engine is kept for programs with short jobs as long as that one took, 6 s at most: programs with long jobs, however many, get half of the
time then. It is kept only while the short jobs use it: once it has stood idle for 20 ms and 8 times what they used, the others get it. A tiny job counts as up to 1 ms, as
the engine is looked at no oftener. Held back is who had more than 100 ms of long jobs lately (a tenth of the time wears off, but not while it waits): for four times as long as one of its
long jobs takes if WindowServer waits, or another user who had less, counted from the last long job, whoever's it was, so that several programs can't take turns; else, counted from its own last job, for half a
second at most. A new program is held back for half a second at most, if another new one of the same user has just had a long job or one was stopped. WindowServer never is.
What a program used counts for those of its user that come after it, so a new one each time isn't always the first.

Before its work starts a program may wait for sync objects of others. One that came from another program holds it for a second at most if no submitted work has promised the point, for ten else;
then the work starts, as if the point were reached.

Points of sync objects that threads wait for count too: 4,096 for a program, 16,384 in all, three quarters of that for one user, as a signal goes through those of its object under a lock that everybody needs.
Transfers from one object to the next aren't counted: a signal goes through 512 of them at a time, and what is left is done by a thread, each program in turn.

## System sleep
Before it, what runs is finished or stopped, the clients' registers are saved, the engine is reset and let go. After it, all GGTT entries, clock and registers are
set anew and the waiting jobs run; programs notice nothing but the time. Seen in a VM (the chip loses everything there too): 4 sleeps, 3 under three working clients.
The picture after a sleep is AnathemaFB's own mode set, so an HD 4600 (8086:0412) whose monitor it drives itself may sleep with this driver running or not. Never tried on a PC that macOS was started on directly.

## Threads that outlive their job
The manual says that the thread spawner keeps no books of child threads, so this was tried on the chip (`hgt_vfio child`, 2026-12-23), also with another program's job right behind. Requests that ran, and that hung the engine:

| from | one child | a relay: each child asks for the next and ends at once |
|---|---|---|
| media pipeline (refused by the parser) | 29, 0 | 32, 0 (also 1,000 links) |
| compute | 37, 35 | 0, 76 |
| pixel | 34, 37 | 0, 76 |
| vertex | 34, 37 | 0, 76 |

Whether a single child runs depends on what was before: right after other work it nearly always hangs, after 100 ms of idling 47 of 48 ran. A relay from the last three hangs at its first or second link, even with
two links, so it has not been seen what the ring's flush would do between two of them. In no run was a job seen to end before its last child, but for two of them (one compute, one
pixel; log c8d) that isn't proven: the child's counting never reached memory, its last write did, and the test didn't note whether that was there when the job ended. The job took 30.9 and 30.2 ms, as long as such a child
runs. In a third run of this kind (pixel, log c8e) it was there. A hung job is stopped and
counted like any other; the other program's job behind it was right every time, and the clearing never missed a thread. The clearing is the second net.
Between two links of a relay no thread is there for the clearing to miss, only a request that waits. One bit of the engine's list of units at rest tells: INSTDONE (0x206c) bit 21 said "busy" in all of 1.28 million readings during media relays, 640,000 of them
with no thread in any row, and "at rest" in all 1,000 of a resting engine (`hgt_vfio relaybits 20`, 2026-12-23). So the driver asks for it at each change of client, after the engine has stopped: still busy after 2 ms means that the engine is reset and the client
before is out. In 833,271 changes it never came to that, and had to ask again twice. Not shown: that the bit still says so once the job counts as done, since no relay has ever outlived its job.

## What a change of client costs (HD 4600, `hgt_vfio cost`)
About 95 us, 56 of them clearing. The 4.5 ms before were mostly the clock: the engine ignores a clock request while RP_CONTROL is off and ran at 200 MHz.
