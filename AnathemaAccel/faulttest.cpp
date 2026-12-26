// Host test of what AnathemaAccel does when something below or above it fails:
//   clang++ -std=gnu++17 -Wall -Wextra -Werror -fsanitize=address,undefined -pthread faulttest.cpp -o /path/faulttest && /path/faulttest
// run from this folder (it reads the Info.plists)
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string>

static std::string file(const char *path)
{
	std::string s;
	FILE *f = fopen(path, "r");
	assert(f);
	for (int c; (c = fgetc(f)) != EOF;)
		if (c != '\n' && c != '\t') s += (char)c;
	fclose(f);
	return s;
}

// xnu, IOCatalogue::terminateDrivers: only this key makes `kmutil unload` stop before the first service is terminated
static void unloadRefused()
{
	for (const char *p : {"Info.plist", "../AnathemaMetalNub/Info.plist"})
		assert(file(p).find("<key>OSBundleAllowUserTerminate</key><false/>") != std::string::npos);
}

int main()
{
	unloadRefused();
	puts("AnathemaAccel faults: ok");
}
