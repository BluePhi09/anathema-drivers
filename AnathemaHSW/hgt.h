// hgt: the 3D engine of Intel's Haswell graphics (Gen7.5 GT2), portable core: bring-up, GGTT, separate address spaces,
// ring submission, hang detection and reset. No IOKit in here: the kext (hw glue in backend.cpp), the simulated chip
// (tests/sim.h) and the vfio harness (tests/hgt_vfio.cpp) supply registers, memory and time through HgtOps.
//
// One client's work is on the ring at a time. A change of client waits until the engine is idle and stops it, saves the
// old client's registers while its own page directory is still loaded, loads the new directory with the ring disabled,
// and starts again (docs in README.md). Linux switched directories from inside a running ring, found that unstable on
// Gen7 and gave up separate spaces; one space for everybody would let any program read any other's pictures.
//
// The caller serialises all calls (one lock). hgtPump() does the work; call it on an interrupt and from a timer.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>

struct HgtMem {                         // DMA memory, zeroed, write-back cached (the chip shares the CPU's last level cache)
	void *cpu;
	uint64_t *bus;                      // address of each 4 KB page as the chip sees it
	uint32_t pages;
	void *handle;                       // the supplier's
};

struct HgtOps {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t v);
	uint64_t (*now)(void *ctx);         // ns
	void (*delay)(void *ctx, uint32_t us);
	bool (*alloc)(void *ctx, uint32_t pages, HgtMem *out);
	void (*free)(void *ctx, HgtMem *m);
	bool (*read)(void *ctx, uint64_t bus, void *to);    // copies a client's 4 KB page into the kernel's memory
	uint64_t (*random)(void *ctx);
	void (*log)(void *ctx, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

enum {
	HGT_GUARD = 128,                    // entries above the display's range that we leave alone: it reads ahead
	HGT_GGTT_END = 524288,
	HGT_SPACES = 128,                   // clients at once; [0] is the kernel's own
	HGT_RING_PAGES = 64,
	HGT_CTX_PAGES = 17,                 // HSW_CXT_TOTAL_SIZE
	HGT_JOBS = 256,                     // jobs waiting or running
	HGT_JOB_BATCHES = 16,               // batches in one job
	HGT_COPY_PAGES = 12288,             // 48 MB for the copies of all jobs' batches, in pieces of 1 MB, each taken when first needed
	HGT_CHECKS = 4,                     // batches being checked at once
	// What one process and what one user's processes together may have of each: something is always left for other users
	HGT_OWN_SPACES = 8, HGT_OWN_JOBS = 64, HGT_OWN_COPY = 2304,
	HGT_USER_SPACES = HGT_SPACES * 3 / 4, HGT_USER_JOBS = HGT_JOBS * 3 / 4, HGT_USER_COPY = HGT_COPY_PAGES * 3 / 4, HGT_USER_CHECKS = HGT_CHECKS - 1,
};
static const uint64_t HGT_VA_SIZE = 1ull << 31;       // addresses a client has

enum { HGT_OK = 0, HGT_EINVAL = -1, HGT_ENOMEM = -2, HGT_EFULL = -3, HGT_EDEAD = -4, HGT_ELOST = -5, HGT_EREFUSED = -6, HGT_EAGAIN = -7 };

// The program behind a connection. A number is used again and a program can start itself anew: what stays is whose it is and its code
struct HgtOwner { uint32_t pid, uid; uint8_t code[20]; };       // pid 0: nobody's. code: the signature's hash of the code

// The engine is shared between users first and then between a user's processes: else whoever starts more processes gets more. WindowServer is a user of its own
struct HgtUser {
	uint32_t uid, refs, jobs;           // refs: its processes. With none it is remembered until the place is needed, so that leaving pays no debts
	uint64_t used, floor;               // time on the engine and for checking batches; HgtProgram.used of its process that had the engine last
	uint64_t endedAt;                   // when its last job ended: from then on what it had more than others wears off
	uint64_t lost, lostAt;              // time that others lost to its programs' jobs (HGT_LOST_*); right for this time
};
// A process and what it has of the engine, through all its connections
struct HgtProgram {
	HgtOwner who;
	HgtUser *user;
	uint32_t refs, jobs, copy, checks;  // connections; jobs waiting or running; pages of copies; batches being checked
	bool ran;                           // one of its jobs has ended
	uint64_t used, given;               // time on the engine and for checking its batches, to share it out evenly; what of that it only started with, not to be ahead of the others
	uint64_t longUntil, longNs;         // now + ten times what its long jobs took lately: the tenth of the time that they may take wears it off. How long one of them takes
	uint64_t endedAt, since;            // when its last job ended; since when it has had a job waiting or running, or its last one's end
};
static const uint64_t HGT_PICTURE_NS = 16000000;       // a job or part of one that took longer than a picture of the desktop's may: the engine is kept for short ones for as long afterwards
static const uint64_t HGT_LONG_NS = 50000000, HGT_LONG_FEW_NS = 100000000, HGT_LONG_FOR_NS = 30ull * 1000000000;     // a long job; a program with no more of them lately isn't held back; so long it is known for them at most
static const uint64_t HGT_NEXT_NS = 20000000, HGT_KEEP_NS = 6ull * 1000000000, HGT_HOLD_NS = 500000000, HGT_IDLE_NS = 20000000;       // so soon after a job the next one of its program is expected; so long the engine is kept for short jobs at most, for those of the same user and before new programs, and so long idle
enum { HGT_IDLE_PER_USE = 8, HGT_KEEP_PER_JOB = 4 };    // idle also for so many times what the short jobs used; nobody is held back for more than so many of its own long jobs
static const uint32_t HGT_ANY_USER = ~0u, HGT_DESKTOP = 88;      // _windowserver: never held back, as nobody sees anything without it

struct HgtSpace {
	bool open, dead;                    // dead: it hung the engine; nothing more is taken from it
	uint32_t idx;
	uint32_t pdPage;                    // GGTT entry where its 512 directory entries sit
	uint32_t ctxGGTT;                   // its register image
	HgtMem ctx, scratch, scratchPT;     // a scratch page of its own: a shared one would be a window between clients
	HgtMem pt[512];
	bool stale;                         // its directory has entries that the chip hasn't read: load it again before its next job
	uint64_t leftNs;                    // when it left
	bool hold, leaving;                 // hold: nothing more goes on the ring, someone waits for its end. leaving: nobody waits for its results
	uint32_t hangs;
	HgtOwner owner;
	HgtProgram *prog;
	bool compute;                       // it has set up the compute pipeline: from then on it may dispatch
	bool checking;                      // a job of it is between hgtCheckBegin and hgtCheckEnd
	uint32_t room;                      // pages that its next copy needs, after it has run out of them
	uint64_t wantedAt;                  // when it was last turned away because of others: it waits, though it has nothing in the queue
	uint64_t jobNs;                     // how long its jobs take, or the parts of long ones
	uint32_t pieces;                    // so many pieces of a job go on the ring as one part (HGT_PART_NS)
	uint64_t fineUntil;                 // a single piece took longer than a part should: until then its jobs are cut finer
	uint64_t submitted, completed;      // its own job numbers. completed: nothing of it runs any more, also after a hang
	uint64_t good;                      // the last one that the chip finished
};

// How long a job may take while others wait: HGT_JOB_MS. But each user has an account of the time that others lost to its programs' jobs that were stopped, or that
// nobody could expect: longer than twice what the program's long jobs have taken lately, or than HGT_USUAL_NS if it had none. A second of it wears off in HGT_LOST_WEARS. With more than HGT_LOST_FREE
// on it, the user's jobs are stopped when they take longer than that. Nobody is refused, and WindowServer has no such account
static const uint64_t HGT_ASK_NS = 100000000;                 // nothing comes of what is on the ring for so long: does the chip answer at all?
static const uint64_t HGT_USUAL_NS = 100000000, HGT_LOST_FREE = 6ull * 1000000000, HGT_LOST_MOST = 9ull * 1000000000;       // two jobs stopped at the limit; it never grows over the second
enum { HGT_LOST_WEARS = 30, HGT_JOB_MS = 3000, HGT_JOB_ALONE_MS = 10000, HGT_LEAVE_MS = 3000, HGT_RING_JOBS = 4,
	HGT_BACK_MS = 20000, HGT_BACK_POWER_MS = 5000 };          // an engine that doesn't come back from a reset is asked for so long       // of a job alone; of one whose program is gone, alone; what is on the ring can't be taken back

// A job of several dispatches or many draws goes on the ring in parts, and between two of them other programs may have the engine: nothing can be stopped inside of a command. A part has as many
// pieces (hgt_parse.h, HP_MARK) as took so long the last time, at most four times as many as the last one, and at first a single one
static const uint64_t HGT_PART_NS = 5000000, HGT_FINE_NS = 30ull * 1000000000;
static const uint64_t HGT_DESK_SLICE_NS = 200000;       // so long a client may go on with its own jobs while WindowServer waits (else sliceUs): two changes of client
enum { HGT_COARSE = 64 };               // so many pieces in a part: they are tiny, and fewer marks will do

struct HgtBatch { uint32_t va, bytes; };
struct HgtJob {
	HgtSpace *s;
	uint64_t seq;                       // of the space
	uint32_t n;
	HgtBatch b[HGT_JOB_BATCHES];        // only if unchecked
	uint32_t copyPage, copyPages;       // the checked copy of its batches, and behind it what the ring does
	uint32_t progAt, progLen, progDone; // in dwords. progDone: that went on the ring
	uint64_t partNs;                    // when its last part went there
	bool open;                          // what went last there ended without waiting for its groups: `shut` comes before anybody else gets the engine
	bool bound;                         // what went last there didn't end with a mark: the rest follows at once, whoever waits
};
struct HgtPart {                        // of a job, on the ring
	HgtJob *j;
	uint32_t crumb, ringEnd, pieces;    // breadcrumb value
	uint32_t dirs;                      // status page: the directory that the chip used before it, and after it
	bool last;                          // the job's last
};

// parts of a change of client: old one off the ring; engine stopped; started for the clearing; clearing; stopped; started; new one's registers
enum { HGT_PARTS = 7 };
struct HgtStats { uint64_t desk[6], jobs, switches, switchNs, switchNsMax, resets, hangs, badDir, asleep, clears, clearNs, reclears, partNs[HGT_PARTS], reined, wrongRuns, oddDir, parts, cuts, spawns, spawnWaits, kept, refused, copied, parseNs; };     // desk: WindowServer's jobs by the time from the end of its last one, below 0.1, 0.3, 1, 4 ms, more; and those sent while it had others; parts: of jobs; cuts: jobs that others came in between of, or a sleep; reined: jobs stopped sooner because of their user's account; wrongRuns: jobs that ran, or may have, with a wrong directory; oddDir: only its lowest bits read differently; spawns: changes of client at which a thread was still to start, and the engine was reset; spawnWaits: at which that had to be asked more than once; asleep: refused register accesses; reclears: clears that had missed a thread or a half slice; kept: jobs taken before older ones of others

// A job's batches being copied and checked, which needs no lock: the parser reads only the client's pages, which stay while its space is `checking`
struct HgtCheck {
	HgtSpace *s;                        // nullptr: free
	HgtBatch b[HGT_JOB_BATCHES];
	uint32_t n, at, pages;              // its part of the copies' memory
	HgtMem prog, page;                  // the parser's ring part and page
	bool compute, fine, coarse;
	uint32_t end, progAt, progLen, badVa, badCmd;
	const char *why;
	int e;
	uint64_t ns;
};

struct Hgt {
	HgtOps ops;
	bool closing;                       // set by the caller before hgtStop: nothing new is checked. Then it waits until checks is 0
	uint32_t checks;
	HgtCheck check[HGT_CHECKS];
	HgtProgram program[HGT_SPACES];
	HgtUser user[HGT_SPACES];
	uint64_t shortUntil, strictUntil;   // the engine has done long jobs: until then those with short ones go first; and until then also before programs nobody knows yet,
	uint32_t strictUser;                // of this user, whose last new one had a long job
	uint64_t keepFrom, keepBusy, keepShort;     // the last long job's end; what the engine has worked since, and of that for programs with short jobs
	bool up, lost;                      // lost: the engine no longer works; nothing runs until the next hgtStart
	bool awake;                         // the chip has acknowledged forcewake: only then registers below 0x40000 are touched
	bool swizzled;                      // TILECTL's swizzle bit was on when we came: put back when we go
	bool power;                         // from the start of the engine, or the way into sleep, until it is in use (again)
	bool toSleep;                       // in hgtSleep: what runs has to end soon
	bool slept;                         // between hgtSleep and hgtWake: the chip isn't touched, jobs wait
	bool stuck;                         // it didn't even answer the reset: it may still use its memory, so none is given back
	uint32_t border;                    // first GGTT entry above the CPU's aperture. Below it is the display's (AnathemaFB)
	HgtMem ring, hws, scratch, golden, eu, euBatch;     // eu, euBatch: the job that clears what a client left in the execution units; its commands
	uint32_t euPde, euVa;                   // where it is now in the kernel's own space: at another place each time
	uint32_t tail;                      // bytes, where we write next
	uint32_t ringDone;                  // the chip has read up to here
	HgtMem chunk[HGT_COPY_PAGES / 256];                 // copies of batches
	uint8_t copyUsed[HGT_COPY_PAGES];
	bool noSplit;                       // the level 3 cache didn't take its split: atomics stay out of it
	bool irq;                           // the engine says when a job is done: set with hgtIrq
	bool everyCut;                      // tests only: a job stops behind each dispatch and draw, dispatches are split in four, and the engine goes through a whole change of client there: what doesn't survive that shows
	bool onePiece;                      // tests only: the same without the change, so that others who wait get their turn at each
	bool unchecked;                     // tests only: clients' batches run as they are
	uint32_t crumb;                     // last breadcrumb handed out
	HgtSpace space[HGT_SPACES];
	HgtSpace *cur;                      // whose directory and registers are loaded
	HgtJob job[HGT_JOBS];
	uint8_t order[HGT_JOBS];            // which job is where in the queue: [done, put) in order; [done, issued) are on the hardware. Of the last of these a rest may be missing there; once nothing of it is there any more, it waits again as the first one
	uint32_t done, issued, put;
	HgtPart part[HGT_RING_JOBS];        // what is on the ring: [partDone, partPut)
	uint32_t partDone, partPut;
	uint32_t jobMs, jobAloneMs, leaveMs;        // when a job is stopped: running for so long, counted from when somebody else began to wait; when nobody does; when nobody waits and its program is gone, counted from then
	uint64_t startNs, issueNs, waitNs;  // of the oldest part on the ring; when something last went there; since when somebody else waits (0: nobody)
	uint64_t usedFloor;                 // HgtUser.used of whoever had the engine last: nobody saves up time while idle
	uint64_t silentNs;                  // the chip hasn't answered since then, with something on the ring
	uint32_t silences, again;           // how often it was silent or a write to it was lost; how often it was told of what is on the ring once more
	bool unbound;                       // entries of the chip's address table were written and didn't get there
	HgtSpace *twice;                    // its directory wasn't loaded right: it gets one more try
	HgtSpace *residue;                  // whose data may still be in the execution units; HGT_NOBODY: of someone who is gone
	bool keepResidue;                   // tests only: shows that there is something to clear
	uint32_t mark, looks, rest;         // of the clearing job
	uint32_t sliceUs;                   // so long a client may go on with its own jobs while another waits
	uint64_t sliceNs;                   // when the current one got the engine
	uint64_t resetNs, wakeNs;           // the last reset and the last wake from a system sleep, 0: none
	uint64_t partAt;
	uint32_t goldenDirs, goldenDir[4];  // where the register image holds the directory's address
	HgtStats st;
};

#define HGT_NOBODY ((HgtSpace *)1)

bool hgtProbe(uint16_t device);                         // a chip we know
int hgtStart(Hgt *h, const HgtOps *ops, uint64_t aperture);     // h zeroed by the caller; aperture: length of BAR 2
void hgtStop(Hgt *h);                                   // engine stopped, our GGTT entries empty, memory given back
// Around a system sleep, in which the chip loses every register and GGTT entry. What runs is finished first (or stopped after the usual
// time), what waits runs after hgtWake; the clients notice nothing. In between only these two and hgtStop may be called
void hgtSleep(Hgt *h);
int hgtWake(Hgt *h);
void hgtPump(Hgt *h);                                   // retires, detects hangs, feeds the ring
void hgtLose(Hgt *h);                   // a test's: the engine is given up as after a reset that didn't help
void hgtIrq(Hgt *h, bool on);                           // GTIMR, GTIER, GTIIR and the master bit are the caller's: whoever owns the device's interrupt
bool hgtIdle(const Hgt *h);
uint32_t hgtNextLook(const Hgt *h, uint64_t now, bool irqs);   // us until the worker should pump again if nobody wakes it

HgtSpace *hgtOpen(Hgt *h, int *err, const HgtOwner &owner = {});
bool hgtClose(Hgt *h, HgtSpace *s);                     // drops what waits, waits for what runs (or resets the engine); returns as hgtQuiesce
int hgtMap(Hgt *h, HgtSpace *s, uint64_t va, const uint64_t *bus, uint32_t pages);
int hgtUnmap(Hgt *h, HgtSpace *s, uint64_t va, uint32_t pages);
// After it returns true nothing of s is in the chip, until the caller gives up its lock. In that time hgtUnmap: a job that runs, or lies on the ring, needs its program's pages.
// Then they can be given back. False: keep them for good
bool hgtQuiesce(Hgt *h, HgtSpace *s);
bool hgtTryQuiesce(Hgt *h, HgtSpace *s);                // the same without waiting. False: not yet, call again soon; until then nothing more of s starts
void hgtLeave(Hgt *h, HgtSpace *s);                     // before hgtClose: drops what waits; what runs is stopped soon
// A job in three steps, the middle one without the caller's lock, so that a long batch keeps nobody else waiting. Begin: HGT_EFULL: later
// again. End, always after a Begin that went well: HGT_EAGAIN: at once again from Begin, with more room. HGT_OK: wake whoever calls hgtPump
int hgtCheckBegin(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, HgtCheck **out);
void hgtCheck(Hgt *h, HgtCheck *c);
int hgtCheckEnd(Hgt *h, HgtCheck *c, uint64_t *seq);
int hgtSubmit(Hgt *h, HgtSpace *s, const HgtBatch *b, uint32_t n, uint64_t *seq);      // the three in one

bool hgtReset(Hgt *h);                                  // for tests: resets the idle engine
// for tests: runs dwords on the ring itself (privileged), in the kernel's own context
int hgtRunRing(Hgt *h, const uint32_t *dw, uint32_t n);
uint32_t hgtHwsRead(Hgt *h, uint32_t dword);
enum { HGT_HWS_CRUMB = 0x40, HGT_HWS_DIR = 0x42, HGT_HWS_TEST = 0x80, HGT_HWS_JOBS = 0x100 };    // dwords in the status page
uint32_t hgtHwsGGTT(const Hgt *h);
uint32_t hgtLeftovers(Hgt *h);                          // GGTT entries and memory that belong to no client but are in use: 0
