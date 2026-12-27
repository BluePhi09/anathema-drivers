// SPDX-License-Identifier: MIT
// Host test of nub.cpp: AnathemaGA names the Metal plugin while start() still runs, and stop() comes before start() is through.
//   test.sh builds it; the bit of IOKit it needs is here
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { printf("nub_test.cpp:%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define ANA_METAL_MARK "test"
#define OSDynamicCast(t, p) ((t *)(p))
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, p)
#define IOLog(...) ((void)0)
struct Meta { unsigned size; unsigned getClassSize() const { return size; } };
struct OSString { const char *s; const char *getCStringNoCopy() { return s; } };
struct OSIterator;
struct IOService;
struct IONotifier { int removed = 0; void remove() { removed++; } };
typedef bool (*Handler)(void *, void *, IOService *, IONotifier *);
struct OSIterator { IOService *getNextObject() { return nullptr; } void release() {} };
static int gIOPublishNotification;
static IONotifier made;
static Handler handler;
static void *handlerFor;
static IOService *already;           // an AnathemaGA that published itself after the first look
struct IOService {
	static const Meta *metaClass;
	OSString plugin{nullptr};
	int terminated = 0;
	virtual ~IOService() {}
	virtual bool start(IOService *) { return true; }
	virtual void stop(IOService *) {}
	OSString *getProperty(const char *) { return plugin.s ? &plugin : nullptr; }
	void setProperty(const char *, const char *) {}
	void removeProperty(const char *) {}
	const char *getName() { return "AnathemaGA"; }
	uint64_t getRegistryEntryID() { return 1; }
	void registerService() {}
	void terminate() { terminated++; stop(nullptr); }        // the other thread is as fast as can be
	static void *serviceMatching(const char *) { return nullptr; }
	static OSIterator *getMatchingServices(void *) { static OSIterator i; return &i; }
	static IONotifier *addMatchingNotification(int, void *, Handler h, void *t, void *, int)
	{
		handler = h; handlerFor = t;
		if (already) h(t, nullptr, already, &made);
		return &made;
	}
};
struct IOAccelerator : IOService { static const Meta *metaClass; };
static const Meta sm{sizeof(IOService)}, am{sizeof(IOAccelerator)};
const Meta *IOService::metaClass = &sm, *IOAccelerator::metaClass = &am;
static bool PE_parse_boot_argn(const char *, void *p, size_t) { *(uint32_t *)p = 1; return true; }
#include "nub.cpp"

int main()
{
	IOService ga, other;
	ga.plugin.s = "AnathemaMetal-x";
	for (int when = 0; when < 4; when++) {     // GA during start, GA later, never, another without the name
		made.removed = 0;
		already = when == 0 ? &ga : when == 3 ? &other : nullptr;
		AnathemaMetalNub n;
		CHECK(n.start(nullptr));
		if (when == 1) handler(handlerFor, nullptr, &ga, &made);
		CHECK(n.terminated == (when < 2));
		if (when > 1) { CHECK(!made.removed); n.stop(nullptr); }
		CHECK(made.removed == 1);
		n.stop(nullptr);                   // a second time does nothing
		CHECK(made.removed == 1);
	}
	printf("nub: ok\n");
}
