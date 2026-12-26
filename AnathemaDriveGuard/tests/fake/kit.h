// SPDX-License-Identifier: MIT
#pragma once
// Just enough of IOKit to run AnathemaDriveGuard.cpp on the host. IOMedia does as Apple's IOMedia.cpp (open source) does: open() and write()
// ask isWritable() each time, and the drive's driver sets it anew when the medium's parameters change.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <map>
#include <string>
#include <vector>
#include <algorithm>
#include <mutex>
typedef int32_t SInt32; typedef uint64_t UInt64; typedef int IOReturn; typedef size_t vm_size_t;
#define kIOReturnSuccess 0
extern std::vector<std::string> gLog;
static inline void IOLog(const char *f, ...) { char b[512]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); gLog.push_back(b); if (getenv("V")) fputs(b, stdout); }
struct OSObject { int rc = 1; virtual ~OSObject() {} virtual void free() { delete this; } void retain() { rc++; } void release() { if (--rc == 0) free(); } };
#define OSDynamicCast(T, o) (dynamic_cast<T *>(o))
#define OSSafeReleaseNULL(x) do { if (x) (x)->release(); (x) = nullptr; } while (0)
#define OSDeclareDefaultStructors(c) public:
#define OSDefineMetaClassAndStructors(c, s)
struct OSString : OSObject { std::string s; OSString(const char *c) : s(c) {} const char *getCStringNoCopy() { return s.c_str(); } };
struct OSBoolean : OSObject { bool v; OSBoolean(bool b) : v(b) { rc = 1000000; } };
inline OSBoolean *kOSBooleanTrue = new OSBoolean(true), *kOSBooleanFalse = new OSBoolean(false);
struct Coll : OSObject { std::vector<OSObject *> v; ~Coll() { for (auto o : v) o->release(); } unsigned getCount() { return v.size(); } OSObject *getObject(unsigned i) { return i < v.size() ? v[i] : nullptr; } bool setObject(OSObject *o) { o->retain(); v.push_back(o); return true; } };
struct OSArray : Coll { static OSArray *withCapacity(unsigned) { return new OSArray; } };
struct OSOrderedSet : Coll {};
struct OSDictionary : OSObject { std::map<std::string, OSObject *> m; OSObject *getObject(const char *k) { auto i = m.find(k); return i == m.end() ? nullptr : i->second; } };
struct IORegistryPlane {}; inline IORegistryPlane *gIOServicePlane = nullptr;
enum { kIORegistryIterateRecursively = 1, kIORegistryIterateParents = 2 };
struct IORegistryEntry : OSObject {
	std::string name = "?"; std::map<std::string, OSObject *> props; std::vector<IORegistryEntry *> up, down;
	~IORegistryEntry() { for (auto &p : props) p.second->release(); }
	const char *getName() { return name.c_str(); }
	bool setProperty(const char *k, OSObject *o) { o->retain(); removeProperty(k); props[k] = o; return true; }
	bool setProperty(const char *k, const char *s) { auto *o = new OSString(s); setProperty(k, o); o->release(); return true; }
	bool setProperty(const char *k, bool b) { return setProperty(k, (OSObject *)(b ? kOSBooleanTrue : kOSBooleanFalse)); }
	void removeProperty(const char *k) { auto i = props.find(k); if (i != props.end()) { i->second->release(); props.erase(i); } }
	OSObject *copyProperty(const char *k) { auto i = props.find(k); if (i == props.end()) return nullptr; i->second->retain(); return i->second; }
	OSObject *copyProperty(const char *k, IORegistryPlane *, int opt) { if (auto *o = copyProperty(k)) return o; for (auto *e : opt & kIORegistryIterateParents ? up : down) if (auto *o = e->copyProperty(k, nullptr, opt)) return o; return nullptr; }
	void under(IORegistryEntry *p) { up.push_back(p); p->down.push_back(this); }
};
struct IORegistryIterator : OSObject {
	IORegistryEntry *root; int opt;
	static IORegistryIterator *iterateOver(IORegistryEntry *r, IORegistryPlane *, int o) { auto *i = new IORegistryIterator; i->root = r; i->opt = o; return i; }
	void walk(IORegistryEntry *e, OSOrderedSet *s) { for (auto *c : opt & kIORegistryIterateParents ? e->up : e->down) if (std::find(s->v.begin(), s->v.end(), c) == s->v.end()) { s->setObject(c); walk(c, s); } }
	OSOrderedSet *iterateAll() { auto *s = new OSOrderedSet; walk(root, s); return s; } // like the real one: without the root itself
};
struct IOService : IORegistryEntry {
	static IOService *getResourceService() { static IOService *r = new IOService; return r; }
	virtual IOService *probe(IOService *, SInt32 *) { return this; }
	virtual bool start(IOService *) { return true; }
	IOService *getProvider() { return up.empty() ? nullptr : dynamic_cast<IOService *>(up[0]); }
	void free() override { OSObject::free(); }
};
struct IOLock { std::mutex m; }; static inline IOLock *IOLockAlloc() { return new IOLock; } static inline void IOLockFree(IOLock *l) { delete l; }
static inline void IOLockLock(IOLock *l) { l->m.lock(); } static inline void IOLockUnlock(IOLock *l) { l->m.unlock(); }
enum { kIODirectionIn = 1 };
struct IOBufferMemoryDescriptor : OSObject { std::vector<uint8_t> b; size_t len; static IOBufferMemoryDescriptor *withCapacity(size_t n, int) { auto *d = new IOBufferMemoryDescriptor; d->b.resize(n); d->len = n; return d; } size_t getLength() { return len; } void setLength(size_t n) { if (n > b.size()) abort(); len = n; } void *getBytesNoCopy() { return b.data(); } };
enum { kIOStorageAccessReader = 1, kIOStorageAccessReaderWriter = 3 };
#define kIOMediaWritableKey "Writable"
struct IOStorage : IOService {
	virtual IOReturn rd(uint64_t, IOBufferMemoryDescriptor *, UInt64 *) = 0; IOReturn read(IOService *, uint64_t a, IOBufferMemoryDescriptor *m, void *, UInt64 *g) { return rd(a, m, g); }
};
struct IOBlockStorageDriver : IOService {};
struct IOMedia : IOStorage {
	bool _isWritable = true, whole = false, ejectable = false; uint64_t bs = 512; std::vector<uint8_t> d; int opens = 0; uint64_t broken = ~0ull; bool openFails = false;
	bool isWritable() { return _isWritable; } bool isWhole() { return whole; } bool isEjectable() { return ejectable; } uint64_t getSize() { return d.size(); } uint64_t getPreferredBlockSize() { return bs; }
	bool open(IOService *, int, int a) { if (openFails || (a == kIOStorageAccessReaderWriter && !_isWritable)) return false; opens++; return true; }
	void close(IOService *) { opens--; }
	IOReturn rd(uint64_t at, IOBufferMemoryDescriptor *m, UInt64 *got) override {
		if (at % bs || m->len % bs || at + m->len > d.size()) return 1;
		if (broken >= at && broken < at + m->len) return 2;
		memcpy(m->b.data(), &d[at], m->len); *got = m->len; return 0; }
	void init_again() { _isWritable = true; setProperty(kIOMediaWritableKey, true); } // kIOMessageMediaParametersHaveChanged
};
extern std::string gArg;
static inline bool PE_parse_boot_argn(const char *, uint32_t *v, size_t) { if (gArg.empty()) return false; char *e; unsigned long x = strtoul(gArg.c_str(), &e, 0); if (*e) memcpy(v, gArg.c_str(), 4); else *v = x; return true; }
static inline bool PE_parse_boot_arg_str(const char *, char *v, int n) { if (gArg.empty()) return false; snprintf(v, n, "%s", gArg.c_str()); return true; }
