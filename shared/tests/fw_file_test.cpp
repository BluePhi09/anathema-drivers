// SPDX-License-Identifier: MIT
// fw_file.cpp with real threads: the kext unloaded while a thread waits for a file, and loaded again. The kernel is played below;
// whatever a thread of ours calls after anxFwStop() is a call from code that is gone: a panic in macOS.
#include "../start_again.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <errno.h>
#include "../fw_file.h"

static int bad; static std::atomic<bool> gone; static std::atomic<int> alive, memory, file, registered, opened;
#define T(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); putchar('\n'); } } while (0)
static thread_local bool ours;
static void here(const char *f) { if (ours && gone.exchange(false)) { bad++; printf("FAIL: a thread of the unloaded kext calls %s\n", f); } }
#define PAGE_SIZE 4096
#define EFTYPE 79
static void *IOMallocAligned(size_t n, size_t a) { memory++; return aligned_alloc(a, (n + a - 1) & ~(a - 1)); }
static void IOFreeAligned(void *p, size_t) { memory--; free(p); }
static void *IOMalloc(size_t n) { memory++; return malloc(n); }
static void IOFree(void *p, size_t) { memory--; free(p); }
static void IOLog(const char *, ...) {}
struct IOLock { std::mutex m; std::condition_variable c; };
static IOLock *IOLockAlloc() { memory++; return new IOLock; }
static void IOLockFree(IOLock *l) { memory--; delete l; }
static void IOLockLock(IOLock *l) { here("IOLockLock"); l->m.lock(); }
static void IOLockUnlock(IOLock *l) { l->m.unlock(); }
static void IOLockWakeup(IOLock *l, void *, bool) { l->c.notify_all(); }
enum { THREAD_UNINT, THREAD_AWAKENED = 0, THREAD_TIMED_OUT = 1, kMillisecondScale = 0, KERN_SUCCESS = 0 };
typedef uint64_t AbsoluteTime;
// a second of the driver is 10 ms here
static uint64_t nowUs() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void clock_interval_to_deadline(uint32_t ms, int, uint64_t *t) { *t = nowUs() + ms * 10; }
static int IOLockSleep(IOLock *l, void *, int) { std::unique_lock<std::mutex> u(l->m, std::adopt_lock); l->c.wait(u); u.release(); return 0; }
static std::atomic<bool> still;         // the clock stands still: only a wake-up ends a sleep
static int IOLockSleepDeadline(IOLock *l, void *, AbsoluteTime t, int)
{
	std::unique_lock<std::mutex> u(l->m, std::adopt_lock); uint64_t n = nowUs();
	if (still) { l->c.wait(u); u.release(); return THREAD_AWAKENED; }
	auto r = n >= t ? std::cv_status::timeout : l->c.wait_for(u, std::chrono::microseconds(t - n));
	u.release(); return r == std::cv_status::timeout ? THREAD_TIMED_OUT : THREAD_AWAKENED;
}
static void IOSleep(uint32_t ms) { std::this_thread::sleep_for(std::chrono::microseconds(ms * 10)); here("IOSleep"); }
static bool OSCompareAndSwapPtr(void *o, void *n, void *volatile *p) { return __sync_bool_compare_and_swap(p, o, n); }
struct OSObject { std::atomic<int> refs{1}; void retain() { refs++; } void release() { if (!--refs) delete this; } virtual ~OSObject() {} };
struct OSString : OSObject { static OSString *withCString(const char *) { return new OSString; } };
struct OSArray : OSObject {
	std::vector<OSObject *> v; static OSArray *withCapacity(int) { return new OSArray; } unsigned getCount() { return v.size(); }
	void setObject(OSObject *o) { o->retain(); v.push_back(o); } ~OSArray() { for (auto *o : v) o->release(); }
};
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
struct IOService : OSObject {
	std::mutex m; OSObject *prop = nullptr; std::atomic<bool> inactive{false};
	bool isInactive() { here("isInactive"); return inactive; }
	OSObject *copyProperty(const char *) { std::lock_guard<std::mutex> g(m); if (prop) prop->retain(); return prop; }
	void removeProperty(const char *) { std::lock_guard<std::mutex> g(m); OSSafeReleaseNULL(prop); }
	void setProperty(const char *, OSObject *o) { std::lock_guard<std::mutex> g(m); o->retain(); OSSafeReleaseNULL(prop); prop = o; }
	virtual void registerService() { registered++; }
	bool start(IOService *) { return true; } void stop(IOService *) {} void free() {}        /* for ../../AnxWiFi80211/test/test_offer_again.cpp */
};
typedef int wait_result_t; typedef void *thread_t; static thread_local char me;
static void *current_thread() { return &me; }
static void thread_terminate(void *) {}
static void thread_deallocate(thread_t) {}
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *a, thread_t *)
{
	alive++; std::thread([=] { ours = true; f(a, 0); ours = false; alive--; }).detach(); return KERN_SUCCESS;
}
typedef void *vfs_context_t, *vnode_t; struct Uio { uint8_t *p; uint32_t n; }; typedef Uio *uio_t;
enum { FREAD = 1, VREG = 1, UIO_SYSSPACE, UIO_READ };
#define CAST_USER_ADDR_T(x) ((uint8_t *)(x))
static vnode_t vfs_rootvnode() { here("vfs_rootvnode"); return &file; }
static void vnode_put(vnode_t) {}
static vfs_context_t vfs_context_create(void *) { return &file; }
static void vfs_context_rele(vfs_context_t) {}
static int vnode_open(const char *, int, int, int, vnode_t *v, vfs_context_t) { opened++; *v = &file; return file ? 0 : ENOENT; }
static int vnode_vtype(vnode_t) { return VREG; }
static void vnode_close(vnode_t, int, vfs_context_t) {}
static uio_t uio_create(int, off_t at, int, int) { return new Uio{nullptr, uint32_t(at)}; }
static void uio_addiov(uio_t u, uint8_t *p, uint32_t n) { u->p = p; n = u->n >= 9000 ? 0 : n; if (n) memset(p, 7, n); u->n = n; }
static uint32_t asked; static uint32_t uio_resid(uio_t u) { return asked - u->n; }
static void uio_free(uio_t u) { delete u; }
static int VNOP_READ(vnode_t, uio_t u, int, vfs_context_t) { asked = u->n ? u->n : 1; return 0; }
#define X13 X, X, X, X, X, X, X, X, X, X, X, X, X
#define X {"x.bin", 1, {}}
extern "C" { const char anx_fw_dir[] = "/fw/"; const anx_fw_pin anx_fw_pins[] = {X13, X13, X13, X13, X13, X13, X13, X13, X13, X13, {"a.bin", 9000, {}}, {nullptr, 0, {}}};  /* place 130: one word of bits is not enough */
static_assert(sizeof anx_fw_pins / sizeof *anx_fw_pins == 132, "a.bin is not at place 130");
#undef X
int anx_fw_pin_index(const char *n) { return strcmp(n, "a.bin") ? -1 : 130; } int anx_fw_check(int, const uint8_t *, size_t) { return 0; } }
#define KERNEL
class IOService;
bool anxFwAwait(IOService *nub, const char *driver);
void anxFwGone(IOService *nub);
bool anxFwLater(IOService *nub, uint32_t ms, void (*first)(void) = nullptr);
static const char kAnxStartTries[] = "AnathemaStartTries";
#include "fw_file.inc"

static void ms(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n)); }
static const char *const names[] = {"a.bin"};
static std::atomic<int> firsts; static std::atomic<bool> stuck;
static void first() { T(!registered, "called after the card was matched"); firsts++; while (stuck) ms(1); }
static void unload(const char *what, IOService *card)
{
	anxFwStop(); gone = true; ms(60);                                /* longer than two seconds of the driver */
	gone = false; T(!alive, "%s: a thread still runs", what); T(!memory, "%s: %d pieces of memory left", what, memory.load());
	T(!card->prop, "%s: the card still says that somebody waits", what); T(card->refs == 1, "%s: the card is held %d times", what, card->refs.load());
}
int main()
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	const uint8_t *d; size_t n; auto *card = new IOService;
	for (int round = 0; round < 5; round++) {
		file = 0; registered = 0; still = round & 1;
		T(!anx_fw_need(names, 1) && anxFwAwait(card, "t"), "nobody waits, round %d", round);
		ms(round * 7); T(card->prop, "the card does not say what is missing");
		unload("unloaded while waiting", card); T(!registered, "registered without its file");
		still = false; file = 1;                                                 /* loaded again, now with the file */
		T(!anx_fw_need(names, 1) && anxFwAwait(card, "t"), "nobody waits after the second load, round %d", round);
		for (int i = 0; i < 200 && !registered; i++) ms(5);
		T(registered == 1, "the card is not started once its file is there (round %d)", round);
		T(anx_fw_need(names, 1) && anx_fw_get("a.bin", &d, &n) && n == 9000 && d[8999] == 7, "the file is not in memory");
		unload("unloaded with the file in memory", card);
	}
	/* the card's own object goes while a thread waits for its file; another card's goes on waiting */
	for (int round = 0; round < 3; round++) {
		file = 0; registered = 0; still = true; auto *other = new IOService;
		T(!anx_fw_need(names, 1) && anxFwAwait(card, "t") && !anx_fw_need(names, 1) && anxFwAwait(other, "t"), "nobody waits for two cards"); ms(round * 7);
		card->inactive = true; anxFwGone(card);
		T(card->refs == 1, "the stopped card is still held %d times", card->refs.load()); T(other->refs == 2, "the other card's thread has gone");
		still = false; file = 1; anxFwGone(card); for (int i = 0; i < 200 && !registered; i++) ms(5);
		T(registered == 1, "the other card is not started"); card->inactive = false; card->removeProperty(""); unload("after one card went", other); delete other;
	}
	/* macOS unloads a kext without a running driver after 60 s, and the wait with it */
	{ int all = 0, n = 0; for (int p; n < 1000 && (p = anxStartPause((unsigned)n)) >= 0; n++) { T(p > 0 && p <= 45000, "a pause of %d ms: unloaded before it ends", p); all += p; }
	  T(all > 13 * 60000 && all < 20 * 60000, "tries for %d s", all / 1000); }
	/* a card that did not start is matched again after a pause (start_again.h); a second of the driver is 10 ms */
	for (int round = 0; round < 3; round++) {
		registered = 0; still = false; T(anxFwLater(card, 2000), "nobody waits for the pause to end"); T(!registered, "matched again without a pause");
		for (int i = 0; i < 200 && !registered; i++) ms(5);
		T(registered == 1, "not matched again after the pause"); anxFwGone(card); T(card->refs == 1, "held %d times after the pause", card->refs.load());
		registered = 0; still = true; { auto *n = new OSObject; card->setProperty("", n); n->release(); } T(anxFwLater(card, 300000), "nobody waits"); ms(round * 7);
		unload("unloaded in the pause", card); T(!registered, "matched again by a driver that was unloaded");
		T(anxFwLater(card, 300000), "nobody waits after the second load"); ms(round * 7); card->inactive = true; anxFwGone(card);
		T(card->refs == 1, "held %d times after the card went in the pause", card->refs.load()); T(!registered, "a card that went is matched again"); card->inactive = false;
		still = false; unload("after the pauses", card);
	}
	/* something to do before the match; the stop routine may refuse while a thread is stuck in it, and not for ever */
	for (int round = 0; round < 3; round++) {
		T(anxFwIdle(100), "a driver that never waited is not idle"); firsts = 0; registered = 0; still = false; T(anxFwLater(card, 1000, first), "nobody waits");
		for (int i = 0; i < 200 && !registered; i++) ms(5);
		T(firsts == 1 && registered == 1, "called %d times, matched %d times", firsts.load(), registered.load()); firsts = 0; registered = 0; still = true;
		T(anxFwLater(card, 300000, first), "nobody waits"); ms(round * 7); T(anxFwIdle(5000), "not idle though its thread can end"); T(!firsts && !registered, "called by a driver that is unloaded");
		still = false; stuck = true; T(anxFwLater(card, 100, first), "nobody waits"); for (int i = 0; i < 200 && !firsts; i++) ms(1);
		T(!anxFwIdle(500), "idle with a thread in the kernel"); stuck = false; for (int i = 0; i < 200 && !registered; i++) ms(1);
		T(registered == 1, "the refused stop took the card's match away"); T(anxFwIdle(5000), "still busy"); unload("after a refused stop", card);
	}
	card->release(); anxFwStop(); T(!memory, "a stop of a driver that never waited");
	printf("fw_file: %s\n", bad ? "FAILED" : "ok"); return bad != 0;
}
