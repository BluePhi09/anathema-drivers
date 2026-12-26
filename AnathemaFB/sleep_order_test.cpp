// The messages xnu sends (IOPMrootDomain: 0xf full wake, 9 dark wake, 0 asleep), and whether the card is on after each.
#include "sleep_order.h"
#include <stdio.h>
#include <fstream>
#include <string>

static int bad;
#define CHECK(c, w) do { if (!(c)) { printf("FAIL: %s\n", w); bad = 1; } } while (0)

static bool on = true;
static void hear(uint32_t flags, uint32_t from, uint32_t to)
{
	PowerStep s = powerStep(flags, from, to);
	if (s != PowerStep::none) on = s == PowerStep::on;
}
static void change(uint32_t from, uint32_t to) { hear(CAP_WILL, from, to); hear(CAP_DID, from, to); }

int main()
{
	hear(0, 0, 0xf);                                // what a new client is told
	CHECK(on, "registering switches the card off");
	change(0xf, 9);
	CHECK(on, "a sleep held back in the dark wake has switched the card off");
	change(9, 0xf);
	CHECK(on, "off after the full wake that ends a refused sleep");
	change(0xf, 9);
	hear(CAP_WILL, 9, 0);
	CHECK(!on, "the machine sleeps and the card is on");
	hear(CAP_DID, 9, 0);
	hear(CAP_WILL, 0, 9);
	CHECK(!on, "on before the machine is");
	hear(CAP_DID, 0, 9);
	CHECK(on, "a dark wake leaves the card off, programs run in it");
	change(9, 0);
	CHECK(!on, "the second sleep, straight from the dark wake");
	change(0, 0xf);
	CHECK(on, "off after a full wake");

	// the glue around it, which only macOS can run
	auto text = [](const char *p) {
		std::ifstream f(p);
		std::string r;
		for (char c; f.get(c);)
			if (c != '\n' && c != '\t') r += c;
		return r;
	};
	std::string fb = text("AnathemaFB.cpp"), plist = text("Info.plist");
	CHECK(fb.find("sleepWake = registerPrioritySleepWakeInterest(systemPower, this)") != std::string::npos, "no priority client: told to sleep at the dark wake");
	// xnu, IOCatalogue::terminateDrivers: only this key refuses an unload by hand (kmutil unload -b, kextunload -b, -m and
	// -c CLASS) before the first service is terminated; without it IOGraphicsFamily panics
	CHECK(plist.find("<key>OSBundleAllowUserTerminate</key><false/>") != std::string::npos, "Info.plist lets a running display be unloaded");
	if (!bad) puts("ok");
	return bad;
}
