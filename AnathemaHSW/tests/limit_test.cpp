// One user's programs together leave something of every limit to other users. SPDX-License-Identifier: MIT
#include <initializer_list>
#include "../../NVClean/src/kext/gpulimit.cpp"
#include "../hsw_user.h"
uint32_t testUser[3]; int testTasks, testPid = 1;
uint32_t hswUserOf(kauth_cred_t c) { return hswUserId(c[0], c[1], c[2]); }
void mk_log(const char *, ...) {}
void mk_trace_error(const char *, ...) { abort(); }
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d %s\n", __LINE__, #c); fails++; } } while (0)
static GAccount *open(uintptr_t task, uint32_t uid) { testUser[0] = testUser[1] = testUser[2] = uid; return glimit_open((task_t)task); }
int main()
{
	setbuf(stdout, nullptr);
	const uint64_t G = 1ull << 30;
	glimit_init(); glimit_set(GL_SYSTEM, 4 * G, 8 * G); glimit_set(GL_VIDEO, 1, 1); glimit_set(GL_CHANNELS, 16, 256); glimit_set(GL_CLIENTS, 8, 120);    // a PC with 16 GB
	GAccount *a = open(16, 501), *b = open(32, 501), *w = open(48, 88);
	CHECK(a && b && w && glimit_take(a, GL_SYSTEM, 4 * G) && !glimit_take(a, GL_SYSTEM, 1));
	CHECK(!glimit_take(b, GL_SYSTEM, 3 * G) && glimit_take(b, GL_SYSTEM, 2 * G) && !glimit_take(b, GL_SYSTEM, 4096));        // 6 GB for the user
	CHECK(glimit_take(w, GL_SYSTEM, 2 * G) && !glimit_take(w, GL_SYSTEM, 1));       // WindowServer has the rest
	glimit_give(a, GL_SYSTEM, G); CHECK(glimit_take(b, GL_SYSTEM, G)); glimit_give(b, GL_SYSTEM, 3 * G); glimit_give(a, GL_SYSTEM, 3 * G); glimit_give(w, GL_SYSTEM, 2 * G);
	// the real WindowServer: effective 88, real and saved 0. Root's programs may take all that root may have, it still finds its own
	GAccount *r1 = open(64, 0), *r2 = open(80, 0); testUser[0] = 88; testUser[1] = testUser[2] = 0; GAccount *ws = glimit_open((task_t)96);
	CHECK(glimit_take(r1, GL_SYSTEM, 4 * G) && glimit_take(r2, GL_SYSTEM, 2 * G) && !glimit_take(r2, GL_SYSTEM, 4096) && glimit_take(ws, GL_SYSTEM, 2 * G));
	glimit_give(r1, GL_SYSTEM, 4 * G); glimit_give(r2, GL_SYSTEM, 2 * G); glimit_give(ws, GL_SYSTEM, 2 * G); glimit_close(r1); glimit_close(r2); glimit_close(ws);
	glimit_set(GL_HOOKS, 2048, 8192); for (GAccount *x : {a, b, r1 = open(64, 501)}) CHECK(glimit_take(x, GL_HOOKS, 2048) && !glimit_take(x, GL_HOOKS, 1));       // three programs of one user: the walk of a signal has no more steps than this
	GAccount *r3 = open(80, 501); CHECK(!glimit_take(r3, GL_HOOKS, 1) && glimit_take(w, GL_HOOKS, 2048)); for (GAccount *x : {a, b, r1, w}) glimit_give(x, GL_HOOKS, 2048); glimit_close(r1); glimit_close(r3);
	GAccount *many[200]; int n = 0; for (uintptr_t t = 100; t < 300; t++) if (GAccount *x = open(t * 16, 501)) many[n++] = x;
	CHECK(n == 90 - 2); GAccount *w2 = open(48, 88); CHECK(w2 == w);
	while (n) glimit_close(many[--n]);
	glimit_close(w2); glimit_close(w); glimit_close(a); glimit_close(b);
	for (int k = 0; k < GL_KINDS; k++) CHECK(!glimit_used((GLimit)k));
	CHECK(!accounts);
	CHECK(!testTasks);
	// A driver that gave up keeps buffers for good, and their cost: the program's task must go all the same. launchd ends a login session when
	// loginwindow's task is freed, not when the process ends (HD 4600, 2026-12-27: the next login waited for ever and nothing locked the screen)
	glimit_set(GL_SYSTEM, G, 8 * G); testPid = 7;
	GAccount *k = open(16, 501), *k2 = open(16, 501); CHECK(k && k == k2 && glimit_take(k, GL_SYSTEM, G - 4096) && testTasks == 1);
	glimit_close(k); CHECK(testTasks == 1);                 // still connected once
	glimit_close(k2); CHECK(!testTasks && glimit_used(GL_SYSTEM) == G - 4096);
	k2 = open(16, 501); CHECK(k2 == k && testTasks == 1 && !glimit_take(k2, GL_SYSTEM, 8192));        // connecting anew doesn't get it round its limit
	glimit_close(k2); CHECK(!testTasks);
	testPid = 8; GAccount *other = open(16, 501); CHECK(other && other != k && testTasks == 1 && glimit_take(other, GL_SYSTEM, G));     // a later program at the same address
	glimit_give(other, GL_SYSTEM, G); glimit_close(other); CHECK(!testTasks);
	glimit_give(k, GL_SYSTEM, G - 4096); CHECK(!accounts && !testTasks && !glimit_used(GL_SYSTEM));
	puts(fails ? "limit: FAILED" : "limit: all passed");
	return fails != 0;
}
