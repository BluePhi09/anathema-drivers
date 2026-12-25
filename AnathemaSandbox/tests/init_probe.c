/* A guest test, not run by run.sh (cc -o init_probe init_probe.c on a Mac, any 27.3 or an Anathema system). init_probe: turns a sandbox on the way Chromium does (sandbox/mac/seatbelt.cc, BSD) and says what each step answered.
   init_probe init|init-restored|apply      init_probe pids PATH PID...
   init-restored first puts the function's real first bytes back in this process only (fix273m patched them in the dyld cache). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <libproc.h>
int sandbox_check(pid_t, const char *, int, ...);
extern const int SANDBOX_CHECK_NO_REPORT;
static const char prof[] = "(version 1)\n(define (param-true? p) (string=? (param p) \"TRUE\"))\n(deny default)\n(allow file-read* (subpath (param \"OK\")))\n"
    "(allow file-read* (subpath \"/usr\") (subpath \"/System\"))\n(if (param-true? \"X\") (allow sysctl-read))\n";
static void tryopen(const char *w, const char *p) { errno = 0; int f = open(p, O_RDONLY); printf("  open %s: %s\n", w, f >= 0 ? "allowed" : strerror(errno)); if (f >= 0) close(f); }
int main(int c, char **v) {
    if (c < 2) return 2;
    setvbuf(stdout, 0, _IONBF, 0);
    if (!strcmp(v[1], "pids")) {
        for (int i = 3; i < c; i++) { pid_t p = atoi(v[i]); char n[256] = ""; proc_name(p, n, sizeof n);
            int a = sandbox_check(p, 0, SANDBOX_CHECK_NO_REPORT), ea = errno, b = sandbox_check(p, "file-read-data", 1 | SANDBOX_CHECK_NO_REPORT, v[2]);
            printf("  pid %d %s: sandboxed=%d%s, may read the user's file=%s\n", p, n, a, a < 0 ? strerror(ea) : "", b == 0 ? "yes" : b == 1 ? "no" : strerror(errno)); }
        return 0;
    }
    char ok[1024], sec[1024], in[1100]; snprintf(ok, sizeof ok, "/private/tmp/sbxok"); mkdir(ok, 0755);
    snprintf(in, sizeof in, "%s/f", ok); close(open(in, O_CREAT | O_WRONLY, 0644)); snprintf(sec, sizeof sec, "%s/sbx-secret.txt", getenv("HOME")); close(open(sec, O_CREAT | O_WRONLY, 0644));
    const char *par[] = {"OK", ok, "X", "TRUE", 0};
    int rc = -9; char *err = 0; errno = 0;
    printf("%s: before: sandbox_check(self)=%d\n", v[1], sandbox_check(getpid(), 0, 0));
    if (!strncmp(v[1], "init", 4)) {
        int (*f)(const char *, uint64_t, const char *const[], char **) = dlsym(RTLD_DEFAULT, "sandbox_init_with_parameters");
        unsigned char *b = (void *)f; if (!f) { puts("no such function"); return 3; }
        printf("  first bytes %02x %02x %02x %02x\n", b[0], b[1], b[2], b[3]);
#ifdef __x86_64__
        if (strstr(v[1], "restored")) { vm_address_t pg = (vm_address_t)b & ~0xfffUL; kern_return_t k = vm_protect(mach_task_self(), pg, 0x2000, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
            /* the byte patches of payload.rs: both sites begin 31 c0 c3 90 for 55 48 89 e5 */
            if (k) { printf("  vm_protect %d\n", k); return 3; } memcpy(b, "\x55\x48\x89\xe5", 4); vm_protect(mach_task_self(), pg, 0x2000, 0, VM_PROT_READ | VM_PROT_EXECUTE);
            unsigned char *g = b + (355353202 - 355342340); vm_address_t p2 = (vm_address_t)g & ~0xfffUL; printf("  sandbox_apply_bytecode's first bytes %02x %02x %02x %02x\n", g[0], g[1], g[2], g[3]);
            if (!memcmp(g, "\x31\xc0\xc3\x90", 4) && !vm_protect(mach_task_self(), p2, 0x2000, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) { memcpy(g, "\x55\x48\x89\xe5", 4); vm_protect(mach_task_self(), p2, 0x2000, 0, VM_PROT_READ | VM_PROT_EXECUTE); } }
#endif
        errno = 0; rc = f(prof, 0, par, &err);
        printf("  sandbox_init_with_parameters=%d errno=%d %s\n", rc, errno, err ? err : "");
    } else {
        void *l = dlopen("/usr/lib/libsandbox.1.dylib", RTLD_NOW); if (!l) { puts(dlerror()); return 3; }
        void *(*cp)(void) = dlsym(l, "sandbox_create_params"); int (*sp)(void *, const char *, const char *) = dlsym(l, "sandbox_set_param");
        void *(*cs)(const char *, void *, char **) = dlsym(l, "sandbox_compile_string"); int (*ap)(void *) = dlsym(l, "sandbox_apply");
        void *P = cp(); for (int i = 0; par[i]; i += 2) sp(P, par[i], par[i + 1]);
        void *q = cs(prof, P, &err); printf("  sandbox_compile_string=%s %s\n", q ? "ok" : "NULL", err ? err : ""); if (!q) return 1;
        errno = 0; rc = ap(q); printf("  sandbox_apply=%d errno=%d\n", rc, errno);
    }
    int s = sandbox_check(getpid(), 0, 0); printf("  after: sandbox_check(self)=%d  %s\n", s, s ? "ok" : "CHROMIUM'S CHECK FAILS HERE");
    tryopen("the allowed file", in); tryopen("the user's file", sec);
    return s ? 0 : 5;
}
