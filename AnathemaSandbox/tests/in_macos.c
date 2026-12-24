/* For macOS on our kernel, not for the host tests: what sandbox_check_bulk says about a boxed program's files, and: does a sandbox reach a child on every way to start a process, is it there
 * before the child runs, does it stay over exec, and does its record go at exit? That depends on when the kernel calls the fork
 * and exit hooks, which a fake kernel can't tell.
 * clang -arch x86_64 -O1 in_macos.c -o in_macos -lsandbox && codesign -f -s - in_macos
 * Boot with ansb_enforce=1 ansb_enforce_proc=anxbox, then ./in_macos. Exit code 0: nothing bad. Genuine 27.3 passes too
 * (-arch arm64). Without the fork hook every child is outside; without the exit hook one record per child stays. */
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#define DIR "/private/tmp/anxbox.d"
#define FILE_IN DIR "/closed/f"
extern char **environ;
extern int __sandbox_ms(const char *, int, void *);
extern int sandbox_check(pid_t, const char *, int, ...);
struct sbprof { char *builtin; unsigned char *data; size_t size; };
extern struct sbprof *sandbox_compile_string(const char *, void *, char **);
static char me[] = DIR "/anxbox"; /* the name ansb_enforce_proc has */
static int bad, outside, unstarted;

/* call 0 itself: sandbox_init does nothing on our image (fix273m) */
static void enter_box(void) {
    char *err = 0;
    struct sbprof *q = sandbox_compile_string("(version 1)(allow default)(deny file-read-data (subpath \"" DIR "/closed\"))", 0, &err);
    uint64_t r[4] = { q ? (uintptr_t)q->data : 0, q ? q->size : 0, 0, 0 };
    if (!q || __sandbox_ms("Sandbox", 0, r)) { printf("BAD  no sandbox: %s\n", q ? strerror(errno) : err ? err : "?"); exit(9); }
}
static int check_says_no(int pid) { return sandbox_check(pid, "file-read-data", 1 | 0x40000000 /* a path, no log line */, FILE_IN) != 0; }
static int open_errno(void) { int f = open(FILE_IN, O_RDONLY); return f < 0 ? errno : (close(f), 0); }
/* 0 = as wanted */
static int answer(const char *what, int boxed) {
    int e = open_errno(), no = check_says_no(getpid()), wrong = boxed ? e != EPERM || !no : e || no;
    printf("%s %-42s open: %s, sandbox_check: %s\n", wrong ? "BAD " : "ok  ", what, e ? strerror(e) : "yes", no ? "no" : "yes");
    fflush(stdout);
    return wrong;
}
static int ended(int p) { int s = 0; while (waitpid(p, &s, 0) < 0 && errno == EINTR) continue; return WIFEXITED(s) ? WEXITSTATUS(s) : 128 + WTERMSIG(s); }
static int spawn(char **a, short flags, int *p) {
    posix_spawnattr_t t;
    posix_spawnattr_init(&t);
    posix_spawnattr_setflags(&t, flags);
    int e = posix_spawn(p, a[0], 0, &t, a, environ);
    posix_spawnattr_destroy(&t);
    return e;
}
static void started(int e, int p) { if (e) printf("BAD  not started: %s\n", strerror(e)), bad++; else bad += ended(p) != 0; }
static void *many(void *x) {
    for (int i = 0; i < 100; i++) {
        char *a[] = { me, "quiet", 0 };
        int p = -1;
        if (i & 1) { if (spawn(a, 0, &p)) p = -1; }
        else if (!(p = fork())) _exit(open_errno());
        if (p < 0) __sync_fetch_and_add(&unstarted, 1);
        else if (ended(p) != EPERM) __sync_fetch_and_add(&outside, 1);
    }
    return x;
}
static int in_the_box(void) {
    int p;
    char *say[] = { me, "say", 0, 0 }, *late[] = { me, "late", 0, 0 };
    bad += answer("before", 0);
    enter_box();
    bad += answer("itself", 1);
    if (!(p = fork())) _exit(answer("fork", 1));
    started(0, p);
    say[2] = "fork, execve";
    if (!(p = fork())) execve(me, say, environ), _exit(1);
    started(0, p);
    say[2] = "vfork, execve";
    if (!(p = vfork())) execve(me, say, environ), _exit(1);
    started(0, p);
    say[2] = "posix_spawn";
    started(spawn(say, 0, &p), p);
    say[2] = "posix_spawn, own session";
    started(spawn(say, POSIX_SPAWN_SETSID, &p), p);
    say[2] = "posix_spawn, let go after a stop";
    int e = spawn(say, POSIX_SPAWN_START_SUSPENDED, &p), no = !e && check_says_no(p);
    printf("%s %-42s sandbox_check: %s\n", no ? "ok  " : "BAD ", "posix_spawn, before it has run", no ? "no" : "yes");
    bad += !no;
    if (!e) kill(p, SIGCONT);
    started(e, p);
    say[2] = "posix_spawn in place";
    if (!(p = fork())) spawn(say, POSIX_SPAWN_SETEXEC, &p), _exit(1);
    started(0, p);
    late[2] = "execve, 2 s later"; /* the old image is gone by then: its end must not take the record along */
    if (!(p = fork())) execve(me, late, environ), _exit(1);
    started(0, p);
    late[2] = "posix_spawn in place, 2 s later";
    if (!(p = fork())) spawn(late, POSIX_SPAWN_SETEXEC, &p), _exit(1);
    started(0, p);
    char *chain[] = { me, "chain", "5", 0 }, *script[] = { DIR "/script", 0 }, *none[] = { DIR "/none", 0 }, *data[] = { FILE_IN "2", 0 };
    started(spawn(chain, 0, &p), p);
    started(spawn(script, 0, &p), p);
    for (int i = 0; i < 300; i++) bad += spawn(none, 0, &p) != ENOENT || spawn(data, 0, &p) != EACCES;
    bad += answer("itself, after 600 starts that failed", 1);
    pthread_t t[8];
    for (int i = 0; i < 8; i++) pthread_create(&t[i], 0, many, 0);
    for (int i = 0; i < 8; i++) pthread_join(t[i], 0);
    printf("%s 800 children from 8 threads: %d outside, %d not started\n", outside || unstarted ? "BAD " : "ok  ", outside, unstarted);
    return bad || outside || unstarted;
}
/* sandbox_check_bulk (call 21) as mds asks it: by file id and volume id, one byte per file, set to "refused" first */
struct bulk_req { uint64_t pid, version, op, flags, count, items, reply; };
struct bulk_item { uint64_t id; fsid_t volume; };
static uint64_t version(int p) {
    struct { uint8_t uuid[16]; uint64_t id, parent; int32_t version, original; uint64_t r[2]; } u = { { 0 } };
    return proc_pidinfo(p, 17 /* PROC_PIDUNIQIDENTIFIERINFO */, 1, &u, sizeof u) > 0 ? (uint32_t)u.version : 0;
}
static struct bulk_item item(const char *path) {
    struct stat s;
    struct statfs f;
    if (stat(path, &s) || statfs(path, &f)) perror(path), exit(9);
    return (struct bulk_item){ s.st_ino, f.f_fsid };
}
static int bulk_is(const char *what, struct bulk_req r, uint8_t *b, int err, const char *want) {
    memset(b, 1, 5);
    int e = __sandbox_ms("Sandbox", 21, &r) ? errno : 0, wrong = e != err || b[4] != 1;
    /* '?': no such file or volume; genuine says so about a program without a sandbox too, ours does not look */
    for (int i = 0; i < 4; i++) wrong |= e ? b[i] != 1 : want[i] == '?' ? b[i] != 0 && b[i] != (i == 2 ? ENOENT : EINVAL) : b[i] != (want[i] == '0' ? 0 : want[i] == '1' ? 1 : i == 2 ? ENOENT : EINVAL);
    printf("%s bulk, %-36s errno %d, answers %d %d %d %d\n", wrong ? "BAD " : "ok  ", what, e, b[0], b[1], b[2], b[3]);
    return wrong;
}
static int in_bulk(void) {
    static uint8_t b[5];
    struct bulk_item it[4] = { item(FILE_IN), item(DIR "/script"), item(FILE_IN), item(FILE_IN) };
    it[2].id = 0x7fffffffff11ull, it[3].volume.val[0] = 0x7777;
    int up[2], stay[2], p, r = 0;
    char x = 0;
    if (pipe(up) || pipe(stay)) return 1;
    if (!(p = fork())) { close(stay[1]), enter_box(), write(up[1], "x", 1), read(stay[0], &x, 1), _exit(0); }
    close(stay[0]), close(up[1]), read(up[0], &x, 1);
    struct bulk_req boxed = { (uint64_t)p, version(p), (uintptr_t)"file-read-data", 0, 4, (uintptr_t)it, (uintptr_t)b }, q = boxed;
    r |= x != 'x' || bulk_is("a boxed program", q, b, 0, "10ee");
    q.pid = (uint64_t)getpid(), q.version = version(getpid()), r |= bulk_is("a program without a sandbox", q, b, 0, "00??");
    q = boxed, q.version++, r |= bulk_is("another version of the process", q, b, ESRCH, 0);
    q = boxed, q.count = 0, r |= bulk_is("no files", q, b, EINVAL, 0);
    q = boxed, q.count = 1ull << 40, r |= bulk_is("2^40 files", q, b, ENOMEM, 0);
    q = boxed, q.count = ~0ull, r |= bulk_is("2^64 - 1 files", q, b, ERANGE, 0);
    q = boxed, q.items = 8, r |= bulk_is("files at a bad address", q, b, EFAULT, 0);
    q = boxed, q.reply = 8, r |= bulk_is("answers to a bad address", q, b, EFAULT, 0);
    q = boxed, q.op = 8, r |= bulk_is("the operation at a bad address", q, b, EFAULT, 0);
    q = boxed, q.op = (uintptr_t)"no-such-operation", r |= bulk_is("an unknown operation", q, b, EINVAL, 0);
    close(stay[1]), ended(p);
    return r | bulk_is("a process that has ended", boxed, b, ESRCH, 0);
}
static void put(const char *path, const char *text, int mode) { FILE *f = fopen(path, "w"); if (!f || fputs(text, f) < 0 || fclose(f) || chmod(path, mode)) perror(path), exit(9); }
/* how many processes the kext knows a profile of; -1 on genuine macOS */
static int records(void) {
    char b[600] = "", *p;
    size_t n = sizeof b - 1;
    return sysctlbyname("security.mac.sandbox.eval", b, &n, 0, 0) || !(p = strstr(b, " with_profile=")) ? -1 : atoi(p + 14);
}
int main(int c, char **v) {
    int p;
    setvbuf(stdout, 0, _IOLBF, 0);
    if (c > 1) {
        if (!strcmp(v[1], "quiet")) return open_errno();
        if (!strcmp(v[1], "late")) sleep(2);
        if (!strcmp(v[1], "chain") && *v[2] != '0') {
            char n[2] = { (char)(*v[2] - 1), 0 }, *a[] = { me, "chain", n, 0 };
            return spawn(a, 0, &p) || ended(p);
        }
        return answer(*v[1] == 'c' ? "sixth of a row of posix_spawns" : v[2], 1);
    }
    char copy[2200], *a[] = { me, 0 };
    if (!strcmp(v[0], me)) goto test;
    /* a copy with the name that is enforced: a process's name is its program's */
    mkdir(DIR, 0755), mkdir(DIR "/closed", 0755);
    put(FILE_IN, "x\n", 0644), put(FILE_IN "2", "x\n", 0644);
    put(DIR "/script", "#!/bin/sh\n" DIR "/anxbox say 'a script'\n", 0755);
    snprintf(copy, sizeof copy, "/bin/cp '%s' " DIR "/anxbox", v[0]);
    if (system(copy)) return 9;
    return spawn(a, 0, &p) || ended(p);
test:;
    int before = records();
    if (!(p = fork())) { int r = in_the_box(); fflush(stdout); _exit(r != 0); }
    int r = ended(p);
    if (!(p = fork())) _exit(answer("a child of a program without a sandbox", 0));
    r |= ended(p);
    r |= in_bulk();
    sleep(2);
    int after = records();
    /* other programs come and go in the meantime, a few are no fault */
    if (before >= 0) printf("%s records of processes with a profile: %d before, %d after\n", after > before + 50 ? "BAD " : "ok  ", before, after), r |= after > before + 50;
    printf("%s\n", r ? "FAILED" : "passed");
    return r;
}
