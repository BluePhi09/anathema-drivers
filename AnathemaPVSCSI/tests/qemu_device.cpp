// the driver's core against QEMU's own pvscsi device, without a guest: registers over qtest, memory shared
#include "../src/pvscsi.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>
static std::string shm; static FILE *in, *out; static uint8_t *mem; static const uint32_t MEM = 256 << 20, BAR = 0xe0000000;
static std::string q(const char *f, ...) { va_list a; va_start(a, f); vfprintf(out, f, a); va_end(a); fputc('\n', out); fflush(out); char b[4096]; while (fgets(b, 4096, in)) { if (!strncmp(b, "OK", 2)) return b + 2; if (strncmp(b, "IRQ", 3)) printf("? %s", b); } puts("qemu gone"); if (!shm.empty()) unlink(shm.c_str()); exit(1); }
static uint32_t rd(void *, uint32_t r) { return strtoul(q("readl 0x%x", BAR + r).c_str(), 0, 16); }
static void wr(void *, uint32_t r, uint32_t v) { q("writel 0x%x 0x%x", BAR + r, v); }
static void say(void *, const char *f, ...) { va_list a; va_start(a, f); printf("   log: "); vprintf(f, a); va_end(a); puts(""); }
static Pvscsi pv; static PvDone last; static uint8_t sense[256]; static int back;
static void done(void *, const PvDone &d) { last = d; if (d.sense) memcpy(sense, d.sense, 252); back++; pv.release(d.slot); }
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static int post(uint32_t target, std::string cdb, uint32_t dir, uint32_t bytes, uint32_t pa = 16 << 20, int pieces = 1)
{
	int s = pv.take(&pv); if (s < 0) return -1; PvCmd c{}; c.target = target; c.tag = 0x20; c.cdbLen = cdb.size(); memcpy(c.cdb, cdb.data(), cdb.size()); c.flags = dir; c.bytes = bytes; c.segments = bytes ? pieces : 0;
	for (int i = 0; i < pieces; i++) { auto &e = pv.sg(s)[i]; uint32_t l = bytes / pieces; e.addr = pa + i * l; e.length = i == pieces - 1 ? bytes - i * l : l; e.flags = 0; }
	if (!pv.post(s, c)) { pv.release(s); return -1; } return s;
}
static void run(const char *what, uint32_t target, std::string cdb, uint32_t dir, uint32_t bytes, uint32_t pa = 16 << 20, int pieces = 1)
{
	back = 0; int s = post(target, cdb, dir, bytes, pa, pieces); double t = now(); while (s >= 0 && !back && now() - t < 5) { pv.service(); usleep(200); }
	printf("%-28s slot %d back %d what %d scsi %02x host %02x moved %llu sense %u: %x %02x/%02x\n", what, s, back, last.what, last.scsi, last.host, (unsigned long long)last.moved, last.senseLen, last.senseLen ? sense[2] : 0, last.senseLen ? sense[12] : 0, last.senseLen ? sense[13] : 0);
}
#define S(x) std::string(x, sizeof(x) - 1)
static int wrong;
#define WANT(c) do { if (!(c)) { wrong++; printf("   WRONG: %s\n", #c); } } while (0)
int main(int argc, char **argv)
{
	if (argc < 3) return 2;
	std::string disk = std::string("if=none,id=d,format=raw,discard=unmap,file=") + argv[2];
	int a[2], b[2]; if (pipe(a) || pipe(b)) return 1; shm = "/dev/shm/pvscsi-test." + std::to_string(getpid()); int fd = open(shm.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600); if (ftruncate(fd, MEM)) return 1; mem = (uint8_t *)mmap(0, MEM, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	pid_t p = fork(); if (!p) { dup2(a[0], 0); dup2(b[1], 1); close(a[1]); close(b[0]); std::string o = "memory-backend-file,id=m,size=256M,share=on,mem-path=" + shm;
		execlp(argv[1], "qemu-system-x86_64", "-M", "pc,memory-backend=m", "-accel", "tcg", "-S", "-m", "256", "-object", o.c_str(), "-display", "none", "-nodefaults", "-qtest", "stdio", "-qtest-log", "/dev/null", "-drive", disk.c_str(), "-drive", "driver=null-co,read-zeroes=on,size=1G,latency-ns=3000000000,if=none,id=slow", "-device", "pvscsi,id=pv,addr=4", "-device", "scsi-hd,bus=pv.0,scsi-id=0,drive=d", "-device", "scsi-hd,bus=pv.0,scsi-id=2,drive=slow", (char *)0); _exit(1); }
	close(a[0]); close(b[1]); out = fdopen(a[1], "w"); in = fdopen(b[0], "r");
	auto cfg = [](uint32_t o, uint32_t v) { q("outl 0xcf8 0x%x", 0x80000000 | 4 << 11 | o); q("outl 0xcfc 0x%x", v); }; cfg(0x10, BAR); cfg(4, 6);
	PvOS os{}; os.read = rd; os.write = wr; os.lock = os.unlock = [](void *) {}; os.sleepMs = [](void *, uint32_t ms) { usleep(ms * 1000); }; os.done = done; os.log = say; os.master = [](void *, bool on) { q("outl 0xcf8 0x%x", 0x80000000 | 4 << 11 | 4); q("outl 0xcfc 0x%x", on ? 6 : 2); }; os.lost = [](void *) { printf("   lost\n"); }; os.hung = [](void *, uint32_t t) { printf("   target %u hung\n", t); }; os.changed = [](void *, uint32_t t, bool add) { printf("   target %u %s\n", t, add ? "added" : "removed"); };
	pv.init(os, mem + (1 << 20), 1 << 20, mem + (2 << 20), 2 << 20); bool up = pv.start(); pv.enableInterrupts(); printf("start %d, %u targets\n", up, pv.maxTargets()); if (!up) { kill(p, 9); unlink(shm.c_str()); return 1; }
	run("inquiry", 0, S("\x12\0\0\0\x24\0"), 8, 36); printf("   '%.28s'\n", mem + (16 << 20) + 8); WANT(back == 1 && last.what == PV_DONE && last.scsi == 0 && last.moved == 36);
	run("inquiry, longer buffer", 0, S("\x12\0\0\0\xff\0"), 8, 4096); run("inquiry, no disk there", 1, S("\x12\0\0\0\x24\0"), 8, 36); WANT(last.what == PV_NO_DEVICE);
	run("test unit ready", 0, S("\0\0\0\0\0\0"), 4, 0); run("test unit ready", 0, S("\0\0\0\0\0\0"), 4, 0); run("read capacity", 0, S("\x25\0\0\0\0\0\0\0\0\0"), 8, 8); WANT(back == 1 && last.what == PV_DONE && last.scsi == 0); run("mode sense caching", 0, S("\x1a\0\x08\0\xff\0"), 8, 255); printf("   write cache %d\n", mem[(16 << 20) + 4 + mem[(16 << 20) + 3] + 2] >> 2 & 1); WANT(mem[(16 << 20) + 4 + mem[(16 << 20) + 3] + 2] >> 2 & 1);
	run("block limits", 0, S("\x12\x01\xb0\0\xff\0"), 8, 255); run("provisioning", 0, S("\x12\x01\xb2\0\xff\0"), 8, 255); printf("   LBPU %d\n", mem[(16 << 20) + 5] >> 7); WANT(mem[(16 << 20) + 5] >> 7);
	uint8_t *w = mem + (32 << 20), *r = mem + (48 << 20); for (int i = 0; i < 262144; i++) w[i] = i * 2654435761u >> 24; memset(r, 0, 262144);
	run("write 256K in 128 parts", 0, S("\x2a\0\0\0\x08\0\0\x02\0\0"), 16, 262144, 32 << 20, 128); run("read 256K", 0, S("\x28\0\0\0\x08\0\0\x02\0\0"), 8, 262144, 48 << 20, 61); printf("   same: %d\n", !memcmp(w, r, 262144)); WANT(!memcmp(w, r, 262144));
	run("flush", 0, S("\x35\0\0\0\0\0\0\0\0\0"), 4, 0); WANT(back == 1 && last.what == PV_DONE && last.scsi == 0);
	uint8_t *u = mem + (16 << 20); memset(u, 0, 24); u[1] = 22; u[3] = 16; u[8 + 6] = 8; u[8 + 10] = 2; run("unmap 256K", 0, S("\x42\0\0\0\0\0\0\0\x18\0"), 16, 24); run("read again", 0, S("\x28\0\0\0\x08\0\0\x02\0\0"), 8, 262144, 48 << 20); { int z = 1; for (int i = 0; i < 262144; i++) z &= !r[i]; printf("   zero now: %d\n", z); WANT(z); }
	run("read past the end", 0, S("\x28\0\x7f\0\0\0\0\0\x08\0"), 8, 4096); WANT(last.scsi == 2 && last.senseLen >= 14 && (sense[2] & 15) == 5 && sense[12] == 0x21); run("read more than asked for", 0, S("\x28\0\0\0\0\0\0\0\x01\0"), 8, 4096); run("read less than sent", 0, S("\x28\0\0\0\0\0\0\0\x08\0"), 8, 512); WANT(last.what == PV_ERROR); run("unknown command", 0, S("\xf7\0\0\0\0\0\0\0\0\0"), 4, 0); WANT(last.scsi == 2 && (sense[2] & 15) == 5);
	{ double t = now(); int n = 0, sent = 0; back = 0; while (n < 20000) { while (pv.busy() < 64 && sent < 20000) { post(0, S("\x28\0\0\0\0\0\0\0\x08\0"), 8, 4096, (64 << 20) + sent % 64 * 4096); sent++; } n += pv.service(); if (now() - t > 20) break; } printf("%d reads, 64 at once, %.1f s, back %d, strange %llu\n", sent, now() - t, back, (unsigned long long)pv.count.strange); WANT(back == 20000 && !pv.count.strange && !pv.busy()); }
	run("attention first", 2, S("\0\0\0\0\0\0"), 4, 0);
	{ back = 0; int s = post(2, S("\x28\0\0\0\0\0\0\0\x08\0"), 8, 4096); usleep(50000); double t = now(); bool ok = pv.recover(s, &pv); printf("slow read taken back: %d after %.2f s, what %d host %02x; aborts %llu device %llu bus %llu controller %llu\n", ok, now() - t, last.what, last.host, (unsigned long long)pv.count.aborts, (unsigned long long)pv.count.deviceResets, (unsigned long long)pv.count.busResets, (unsigned long long)pv.count.resets); WANT(ok && back == 1 && last.what == PV_TIMED_OUT); usleep(3200000); pv.service(); WANT(back == 1); }
	run("other disk after it", 0, S("\x28\0\0\0\x08\0\0\0\x08\0"), 8, 4096);
	run("write", 0, S("\x2a\0\0\0\x08\0\0\0\x08\0"), 16, 4096); { auto n = pv.count.flushes; bool ok = pv.flush(3000); printf("own flush %d\n", ok); WANT(ok && pv.count.flushes > n); }
	run("attention after reset", 2, S("\x28\0\0\0\0\0\0\0\x08\0"), 8, 4096);
	{ back = 0; post(2, S("\x28\0\0\0\0\0\0\0\x08\0"), 8, 4096); double t = now(); pv.stop(); printf("stop with one under way: %.2f s, back %d what %d\n", now() - t, back, last.what); WANT(back == 1 && last.what != PV_DONE); memset(u, 0x77, 4096); usleep(3300000); int ok = 1; for (int i = 0; i < 4096; i++) ok &= u[i] == 0x77; printf("   memory left alone afterwards: %d\n", ok); WANT(ok); }
	{ bool ok = pv.bringUp(1000); printf("start again %d\n", ok); WANT(ok); } run("unit ready after it", 0, S("\0\0\0\0\0\0"), 4, 0); run("unit ready after it", 0, S("\0\0\0\0\0\0"), 4, 0); WANT(back == 1 && last.what == PV_DONE && last.scsi == 0);
	kill(p, 9); waitpid(p, 0, 0); unlink(shm.c_str());
	printf(wrong ? "%d WRONG\n" : "AnathemaPVSCSI: all right on QEMU's device\n", wrong);
	return wrong != 0;
}
