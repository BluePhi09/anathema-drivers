/* Names the image a program counter lies in, from the list dyld keeps for debuggers in the program's own memory
 * (struct dyld_all_image_infos, public in mach-o/dyld_images.h). For log lines only: the list can say anything, so every
 * read is a copyin of fixed size, the walk is bounded, and only printable characters leave here. */
#include "ssealign.h"

enum { INFO_COUNT = 4, INFO_ARRAY = 8, MAX_IMAGES = 8192, CHUNK = 16, MAX_PATH = 1024 };
struct entry { uint64_t load, path, date; };    /* struct dyld_image_info */

int sa_image_of(uint64_t infos, uint64_t pc, struct sa_image *out)
{
	struct entry e[CHUNK];
	uint32_t count;
	uint64_t array, load = 0, path = 0;
	unsigned at = 0;
	if (sa_copyin(infos + INFO_COUNT, &count, 4) || sa_copyin(infos + INFO_ARRAY, &array, 8) || !array) return -1;
	if (count > MAX_IMAGES) count = MAX_IMAGES;
	for (uint32_t i = 0; i < count; i += CHUNK) {
		unsigned n = count - i < CHUNK ? count - i : CHUNK;
		if (sa_copyin(array + (uint64_t)i * sizeof *e, e, n * (unsigned)sizeof *e)) return -1;
		for (unsigned k = 0; k < n; k++) if (e[k].load <= pc && e[k].load > load) load = e[k].load, path = e[k].path;
	}
	if (!load) return -1;
	out->offset = pc - load;
	for (unsigned i = 0; i < MAX_PATH; i++) {       /* the last part of the path */
		char c;
		if (sa_copyin(path + i, &c, 1) || !c) break;
		if (c == '/') at = 0;
		else if (at < sizeof out->name - 1) out->name[at++] = c > ' ' && c < 127 ? c : '?';
	}
	out->name[at] = 0;
	return at ? 0 : -1;
}
