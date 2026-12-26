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
		newStart();                             // no memory for the list when the kext was loaded
		OSSafeReleaseNULL(early);
		Drive start = make("start", false), a = make("member", true);
		appears(start); appears(a);
		startedFrom(start.vol);
		T(a.drive->isWritable() && a.drive->props.count(kMount), "without memory: not mounted by itself, and not locked by guess");
		IOLock *l = gLock; gLock = nullptr;
		Drive b = make("member", true);
		appears(b);
		startedFrom(start.vol);
		T(b.drive->props.count(kMount), "without a lock: not mounted by itself");
		gLock = l;
	}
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
		// what can't be read. Each drive is there from the start, so the start drive isn't known yet when they are looked at
		newStart();
		Drive start = make("start", false), a = make("member, its mark unreadable", true), b = make("the same, once", true), c = make("no mark, unreadable near the end", false),
			d = make("no mark, one block too many", false), e = make("member, one block too many", true), f = make("no mark, can't be opened", false), g = make("blocks of 520", false, 520);
		a.drive->broken = b.drive->broken = SIZE - 1024;
		b.drive->failures = 1;
		c.drive->broken = SIZE - 16 * 512;
		for (auto *p : {&start, &d, &e}) p->drive->broken = SIZE - 512;
		memmove(&e.drive->d[SIZE - 1536], &e.drive->d[SIZE - 1024], 512);
		memset(&e.drive->d[SIZE - 1024], 0, 512);
		f.drive->openFails = true;
		start.drive->openFails = true;
		for (auto *p : {&start, &a, &b, &c, &d, &e, &f, &g}) appears(*p);
		startedFrom(start.vol);
		T(ordinary(start), "a start drive that can't be read is locked");
		T(locked(a), "a member whose mark can't be read");
		T(locked(b) && b.drive->props[kWhose] && ((OSString *)b.drive->props[kWhose])->isEqualTo("Intel RST"), "a mark that can be read at the second try");
		T(locked(c), "a drive that can't be read where marks are");
		T(ordinary(d), "a stick that counts one block too many isn't an ordinary one any more");
		T(locked(e), "a member that counts one block too many");
		T(locked(f), "a drive that can't be opened");
		T(locked(g), "a drive with blocks that the guard can't take");
	}
	{
		newStart();
		Drive start = make("start", false), a = make("fine, then unreadable", false), b = make("fine, then in a RAID", false), c = make("broken and slow", false);
		appears(start);
		startedFrom(start.vol);
		appears(a); appears(b);
		a.drive->broken = SIZE - 1024;
		appears(a);
		T(ordinary(a), "a drive found fine is locked because one read failed later");
		a.drive->openFails = true;
		appears(a);
		T(ordinary(a), "a drive found fine is locked because somebody has it open");
		memcpy(&b.drive->d[SIZE - 1024], "Intel Raid ISM Cfg Sig. 1.3.00", 30);
		appears(b);
		T(locked(b), "a drive that was fine and has a mark now");
		c.drive->broken = SIZE - 1024;
		c.drive->slow = 30000;
		const uint64_t before = gNow;
		appears(c);
		T(locked(c) && gNow - before < 40000, "a broken drive holds the start up for more than one of its time-outs");
	}
	{
		// what a person puts in and takes out
		newStart();
		Drive start = make("start", false), stick = make("stick", false), dock = make("member in a dock", true), cd = make("CD", false, 2048), image = make("disk image of a member", true), ram = make("RAM disk", true);
		for (auto *p : {&stick, &dock, &cd, &image}) p->drive->ejectable = true;
		for (auto *m : {cd.drive, cd.part, cd.vol}) m->_isWritable = false;
		cd.drive->broken = SIZE - 2048;
		for (auto *p : {&image, &ram}) {
			auto *d = new OSDictionary;
			d->m["Physical Interconnect Location"] = new OSString(p == &ram ? "RAM" : "File");
			p->drive->up[0]->setProperty("Protocol Characteristics", d);
		}
		for (auto *p : {&start, &stick, &dock, &cd, &image, &ram}) appears(*p);
		startedFrom(start.vol);
		T(ordinary(stick), "a USB stick isn't an ordinary one any more");
		T(locked(dock), "a member in a dock that calls itself removable");
		T(!cd.drive->props.count(kMount) && !cd.drive->props.count(kLocked), "a CD is taken for a member");
		T(ordinary(image) && ordinary(ram), "a disk image or RAM disk is taken for a member");
	}
	{
		newStart("0");
		Drive start = make("start", false), a = make("member", true);
		appears(a);
		startedFrom(start.vol);
		T(ordinary(a), "andriveguard=0 doesn't turn it off");
	}
	{
		// by serial number; the third drive hangs on a USB adapter and says none itself
		newStart("WD-1,S/N_22,00A1");
		Drive start = make("start", false), a = make("one", true), b = make("two", true), c = make("three", true), d = make("four", true);
		const char *serial[] = {"  S/N 22  ", "S/N 2", ""};
		int i = 0;
		for (auto *p : {&a, &b, &c}) {
			auto *v = new OSDictionary;
			v->m["Serial Number"] = new OSString(serial[i++]);
			p->drive->up[0]->setProperty("Device Characteristics", v);
		}
		c.drive->up[0]->setProperty("USB Serial Number", "00A1");
		for (auto *p : {&start, &a, &b, &c, &d}) appears(*p);
		startedFrom(start.vol);
		T(ordinary(a), "a drive whose serial number andriveguard names");
		T(ordinary(c), "a drive whose USB adapter's serial number andriveguard names");
		T(locked(b) && locked(d), "andriveguard names another drive");
		auto why = [](Drive &p) { auto i = p.drive->props.find(kBecause); return i == p.drive->props.end() ? std::string() : ((OSString *)i->second)->s; };
		T(why(b).find("Intel RST") != std::string::npos && why(b).find("andriveguard=S/N_2 ") != std::string::npos, "the reason names the maker and what to type");
		T(why(d).find("andriveguard=0 ") != std::string::npos, "the reason for a drive without a serial number");
		T(why(a).empty() && why(start).empty(), "an ordinary drive has a reason to be read-only");
	}
	printf("AnathemaDriveGuard.cpp: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
