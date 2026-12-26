// Runs AnathemaDriveGuard.cpp itself, on the few pieces of IOKit in fake/: which drives end up read-only, which must not.
// GUARD: the source to test (run.sh gives it broken copies too, which have to fail here). SPDX-License-Identifier: MIT
#ifndef GUARD
#define GUARD "../AnathemaDriveGuard.cpp"
#endif
#include GUARD
std::vector<std::string> gLog;
std::string gArg;
static int bad;
#define T(c, what) do { if (!(c)) { bad++; puts("FAIL: " what); } } while (0)

enum { SIZE = 16 << 20 };
struct Drive { IOMedia *drive, *part, *vol; };  // a drive, a partition on it, and the disk that APFS makes up out of that
static Drive make(const char *name, bool member, uint64_t block = 512)
{
	Drive p{new IOMedia, new IOMedia, new IOMedia};
	p.drive->name = name; p.part->name = "part"; p.vol->name = "volume";
	p.drive->whole = p.vol->whole = true;
	p.drive->bs = block;
	p.drive->d.assign(SIZE, 0);
	p.drive->under(new IOBlockStorageDriver); p.part->under(p.drive); p.vol->under(p.part);
	if (member) memcpy(&p.drive->d[SIZE - 2 * block], "Intel Raid ISM Cfg Sig. 1.3.00", 30);
	return p;
}
static void appears(IOMedia *m) { auto *g = new AnathemaDriveGuard; SInt32 s = 0; T(!g->probe(m, &s), "the guard stays on the drive"); g->release(); }
static void appears(Drive &p) { appears(p.drive); appears(p.part); appears(p.vol); }
static void startedFrom(IORegistryEntry *e)
{
	if (e) IOService::getResourceService()->setProperty(kBootMedia, e);
	(new AnathemaDriveGuardRoot)->start(IOService::getResourceService());
}
static void newStart(const char *arg = "")
{
	IOService::getResourceService()->removeProperty(kBootMedia);
	OSSafeReleaseNULL(early);
	early = OSArray::withCapacity(2);
	rootKnown = false;
	gArg = arg;
}
static bool locked(Drive &p)
{
	for (auto *m : {p.drive, p.part, p.vol}) {
		auto i = m->props.find(kIOMediaWritableKey);
		if (m->isWritable() || m->open(nullptr, 0, kIOStorageAccessReaderWriter) || i == m->props.end() || i->second != kOSBooleanFalse) return false;
	}
	return p.drive->props.count(kMount) && p.drive->props[kMount] == kOSBooleanFalse;
}
static bool ordinary(Drive &p) { return p.drive->isWritable() && p.part->isWritable() && p.vol->isWritable() && !p.drive->props.count(kMount) && !p.drive->props.count(kLocked); }

int main()
{
	{
		newStart();
		Drive start = make("start", false), a = make("member", true), b = make("member with blocks of 4096", true, 4096), c = make("plain", false);
		for (auto *p : {&start, &a, &b, &c}) appears(*p);
		T(a.drive->isWritable(), "locked before the start drive is known: it could be this one");
		T(a.drive->props.count(kMount), "a member's volumes may be mounted before the start drive is known");
		startedFrom(start.vol);
		T(locked(a), "a member, blocks of 512");
		T(locked(b), "a member, blocks of 4096");
		T(ordinary(start) && ordinary(c), "a drive without a mark isn't an ordinary one any more");
		T(!a.drive->opens && !c.drive->opens, "the drive stays open");
	}
	{
		newStart();
		Drive start = make("start", false), a = make("late member", true);
		appears(start);
		startedFrom(start.vol);
		appears(a);
		T(locked(a), "a member that comes when macOS runs");
		auto *n = new IOMedia;
		n->name = "new partition";
		n->under(a.drive);
		appears(n);
		T(!n->isWritable(), "a partition that a member gets later");
		for (int i = 0; i < 3; i++) {
			a.drive->initAgain();
			T(locked(a) && !n->isWritable(), "a member that reports changed parameters");
		}
		appears(a.drive);
		T(a.drive->interested.size() == 1, "a member seen twice is watched twice");
		a.drive->tellInterested(kIOMessageServiceIsTerminated);
		T(a.drive->interested.empty(), "still watched when it is gone");
		start.drive->initAgain();
		T(ordinary(start), "an ordinary drive that reports changed parameters");
	}
	{
		newStart();
		Drive start = make("start", true), a = make("member", true);
		appears(start); appears(a);
		startedFrom(start.vol);
		T(ordinary(start), "the start drive has an old mark, and is locked or not mounted");
		T(locked(a), "the start drive has an old mark, and the real member isn't locked");
	}
	{
		newStart("0");
		Drive start = make("start", false), a = make("member", true);
		appears(a);
		startedFrom(start.vol);
		T(ordinary(a), "andriveguard=0 doesn't turn it off");
	}
	printf("AnathemaDriveGuard.cpp: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
