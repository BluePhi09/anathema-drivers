/* AnathemaAMFI: answers dyld's launch policy question in place of AppleMobileFileIntegrity.
 *
 * 27.3's AppleMobileFileIntegrity is linked codeless (it does not run on a PC), so no MAC policy named "AMFI"
 * exists. dyld asks one at every exec (amfi_check_dyld_policy_self: __mac_syscall("AMFI", 0x5a, {flags, &out})),
 * and when the call fails it takes every permission as denied: no @executable_path, @loader_path or @rpath, no
 * DYLD_ variables. Apple's own programs load by absolute path, so they start anyway; an ordinary third-party
 * app does not ("security policy does not allow @ path expansion").
 *
 * This registers a policy of that name whose only hook is the policy syscall, and whose only call is 0x5a.
 * It RELAXES A SECURITY CHECK compared with the deny-all the missing AMFI gave, and it is weaker than Apple's:
 * it cannot see entitlements (no AMFI), so a hardened-runtime or platform program never gets the DYLD_
 * variables, where Apple's would allow them to one holding the allow-dyld-environment-variables entitlement.
 *
 * It also answers call 0x5f, the trust cache query Security.framework makes for `anchor apple` (trustcache.c), from
 * the build-time list of cdhashes compiled into this kext (tc_data.c, made by build.sh from the file r273 step 81
 * writes). THIS RELAXES A SECURITY CHECK as well: on a Mac only trust caches Apple signed count, here an unsigned list
 * from our build pipeline decides what passes `anchor apple`. It marks nothing as a platform binary in the kernel.
 */
#include <mach/mach_types.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "trustcache.h"

struct proc;
extern int copyin(const user_addr_t uaddr, void *kaddr, size_t len);
extern int copyout(const void *kaddr, user_addr_t udaddr, size_t len);
extern int proc_issetugid(struct proc *p);
extern int csproc_hardened_runtime(struct proc *p);
extern int csproc_get_platform_binary(struct proc *p);
extern int proc_pid(struct proc *p);
extern void proc_name(int pid, char *buf, int size);
extern int printf(const char *, ...);

/* struct mac_policy_conf, the part every xnu has had since 10.5 */
struct anx_policy_conf {
    const char *name, *fullname;
    const char *const *labelnames;
    unsigned int labelname_count;
    const void *ops;
    int loadtime_flags;
    int *field_off;
    int runtime_flags;
    void *list, *data;
};
extern int mac_policy_register(struct anx_policy_conf *conf, unsigned int *handle, void *xd);

/* dyld's flags (dyld's own names, from its open source) */
enum {
    IN_HAS_RESTRICT_SEG = 1 << 1,
    OUT_AT_PATH = 1 << 0, OUT_PATH_VARS = 1 << 1, OUT_CUSTOM_SHARED_CACHE = 1 << 2, OUT_FALLBACK_PATHS = 1 << 3,
    OUT_PRINT_VARS = 1 << 4, OUT_FAILED_LIBRARY_INSERTION = 1 << 5, OUT_LIBRARY_INTERPOSING = 1 << 6,
    OUT_EMBEDDED_VARS = 1 << 7,
};
#define AMFI_SYSCALL_CHECK_DYLD_POLICY_SELF 0x5a
#define ANX_ENOPOLICY 103 /* sys/errno.h hides ENOPOLICY from kexts */

uint64_t anx_dyld_policy(uint64_t in, int setugid, int hardened_or_platform) {
    /* a set-id program or one with a __RESTRICT segment: nothing, as Apple's AMFI answers and as before */
    if (setugid || (in & IN_HAS_RESTRICT_SEG)) return 0;
    /* paths relative to the program itself are no way in from outside: every other program gets them */
    if (hardened_or_platform) return OUT_AT_PATH | OUT_FALLBACK_PATHS;
    return OUT_AT_PATH | OUT_PATH_VARS | OUT_CUSTOM_SHARED_CACHE | OUT_FALLBACK_PATHS | OUT_PRINT_VARS |
           OUT_FAILED_LIBRARY_INSERTION | OUT_LIBRARY_INTERPOSING | OUT_EMBEDDED_VARS;
}

/* kern.anx_dyld_flags, and the boot argument of the same name: -1 (default) is the policy above; any other value
 * is the answer every program gets that is not set-id and has no __RESTRICT segment (0 = the old deny-all). */
static int anx_dyld_flags = -1;
SYSCTL_INT(_kern, OID_AUTO, anx_dyld_flags, CTLFLAG_RW | CTLFLAG_LOCKED, &anx_dyld_flags, 0, "dyld policy answer, -1 = by program");
extern boolean_t PE_parse_boot_argn(const char *arg, void *ptr, int size);

/* the build-time trust cache: tc_data.c holds the file's bytes (or none), checked once at start */
extern const unsigned char anx_tc_blob[];
extern const unsigned int anx_tc_blob_len;
static struct anx_tc anx_tc;
static int anx_tc_entries, anx_tc_status_code;
static char anx_tc_uuid[37];
static uint64_t anx_tc_hits, anx_tc_misses;
SYSCTL_INT(_kern, OID_AUTO, anx_tc_entries, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_entries, 0, "trust cache entries");
SYSCTL_INT(_kern, OID_AUTO, anx_tc_status, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_status_code, 0, "trust cache load status, 0 = ok");
SYSCTL_STRING(_kern, OID_AUTO, anx_tc_uuid, CTLFLAG_RD | CTLFLAG_LOCKED, anx_tc_uuid, sizeof anx_tc_uuid, "trust cache build uuid");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_hits, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_hits, "call 0x5f answered 1");
SYSCTL_QUAD(_kern, OID_AUTO, anx_tc_misses, CTLFLAG_RD | CTLFLAG_LOCKED, &anx_tc_misses, "call 0x5f answered 0");

static int anx_copyin(uint64_t u, void *k, size_t n, void *ctx) { return copyin((user_addr_t)u, k, n); }
static int anx_copyout(const void *k, uint64_t u, size_t n, void *ctx) { return copyout(k, (user_addr_t)u, n); }

static void anx_tc_init(void) {
    static const char hx[] = "0123456789ABCDEF";
    int i, j = 0;
    anx_tc_load(&anx_tc, anx_tc_blob, anx_tc_blob_len);
    anx_tc_entries = (int)anx_tc.count;
    anx_tc_status_code = anx_tc.status;
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) anx_tc_uuid[j++] = '-';
        anx_tc_uuid[j++] = hx[anx_tc.uuid[i] >> 4];
        anx_tc_uuid[j++] = hx[anx_tc.uuid[i] & 15];
    }
    anx_tc_uuid[j] = 0;
    if (anx_tc.status == ANX_TC_OK)
        printf("AnathemaAMFI: trust cache: %u entries, build %s\n", anx_tc.count, anx_tc_uuid);
    else /* fail closed: no entries, call 0x5f answers 0 for everything */
        printf("AnathemaAMFI: rejected trust cache (%s, %u bytes): no entries\n", anx_tc_reason(anx_tc.status), anx_tc_blob_len);
}

static int anx_trust_cache_query(struct proc *p, user_addr_t arg) {
    static int said;
    uint8_t h[ANX_TC_CDHASH];
    int found = 0, e = anx_tc_call95(&anx_tc, arg, anx_copyin, anx_copyout, 0, h, &found);
    if (!e) __atomic_fetch_add(found ? &anx_tc_hits : &anx_tc_misses, 1, __ATOMIC_RELAXED);
    if (said < 24) {
        char name[32] = "";
        said++;
        proc_name(proc_pid(p), name, sizeof name);
        if (e) printf("AnathemaAMFI: call 0x5f from %s: error %d\n", name, e);
        else printf("AnathemaAMFI: call 0x5f from %s: cdhash %02x%02x%02x%02x%02x%02x... %s\n", name, h[0], h[1], h[2], h[3],
                    h[4], h[5], found ? "in the trust cache" : "not in the trust cache");
    }
    return e;
}

static int anx_policy_syscall(struct proc *p, int call, user_addr_t arg) {
    struct { uint64_t in; user_addr_t out; } a;
    uint64_t out;
    int e;
    if (call == ANX_AMFI_CALL_TRUST_CACHE_QUERY) return anx_trust_cache_query(p, arg);
    if (call != AMFI_SYSCALL_CHECK_DYLD_POLICY_SELF) {
        /* every other AMFI call gets what it got while no policy of this name existed (__mac_syscall's
         * ENOPOLICY): the callers are written for that answer */
        static int said;
        if (said < 24) {
            char name[32] = "";
            said++;
            proc_name(proc_pid(p), name, sizeof name);
            printf("AnathemaAMFI: call 0x%x from %s: not answered (ENOPOLICY, as without a policy)\n", call, name);
        }
        return ANX_ENOPOLICY;
    }
    if ((e = copyin(arg, &a, sizeof a))) return e;
    out = anx_dyld_policy(a.in, proc_issetugid(p), csproc_hardened_runtime(p) || csproc_get_platform_binary(p));
    if (out && anx_dyld_flags != -1) out = (uint64_t)(unsigned int)anx_dyld_flags;
    return copyout(&out, a.out, sizeof out);
}

/* struct mac_policy_ops is a table of hook pointers whose slots move between xnu versions. 27.3's __mac_syscall
 * (26C5056a and 26C60, x86_64) finds the policy by name and calls `[ops + 0x3a8](proc, call, arg)`: slot 117,
 * mpo_policy_syscall. (Its two earlier `call [ops + 0x388]` are a check hook it runs on every policy for every
 * policy call: a function there that answers for the wrong hook denies all of them, and nothing starts.)
 * Every other slot stays null (no hook). 512 slots is more than the kernel's table, so no hook lookup of any 27
 * kernel reads past it. */
#define ANX_SLOT_POLICY_SYSCALL (0x3a8 / 8)
static const void *const anx_ops[512] = { [ANX_SLOT_POLICY_SYSCALL] = (const void *)anx_policy_syscall };
static struct anx_policy_conf anx_conf = { "AMFI", "Anathema dyld policy and trust cache (AMFI stand-in)", 0, 0, anx_ops, 0, 0, 0, 0, 0 };
static unsigned int anx_handle;

/* mac_policy_register sleeps while any thread is inside a hook of an already loaded policy, so it runs on its
 * own thread: driver matching never waits on it. Programs started before it returns get the old deny-all. */
extern kern_return_t kernel_thread_start(void (*fn)(void *, int), void *arg, thread_t *out);
extern void thread_deallocate(thread_t t);

extern void anx_qtn_register(void);

static void anx_register_thread(void *arg, int wr) {
    int e = mac_policy_register(&anx_conf, &anx_handle, 0);
    printf("AnathemaAMFI: dyld policy and trust cache \"AMFI\" %s (%d): relaxes the deny-all a missing AMFI gives\n",
           e ? "not registered" : "registered", e);
    /* quarantine.c's policy, on this thread for the same reason */
    anx_qtn_register();
}

int anx_amfi_register(void) {
    thread_t t;
    PE_parse_boot_argn("anx_dyld_flags", &anx_dyld_flags, sizeof anx_dyld_flags);
    sysctl_register_oid(&sysctl__kern_anx_dyld_flags);
    /* before the policy exists: no query is ever answered from a table that was not checked */
    anx_tc_init();
    sysctl_register_oid(&sysctl__kern_anx_tc_entries);
    sysctl_register_oid(&sysctl__kern_anx_tc_status);
    sysctl_register_oid(&sysctl__kern_anx_tc_uuid);
    sysctl_register_oid(&sysctl__kern_anx_tc_hits);
    sysctl_register_oid(&sysctl__kern_anx_tc_misses);
    kern_return_t kr = kernel_thread_start(anx_register_thread, 0, &t);
    if (kr == KERN_SUCCESS) thread_deallocate(t);
    return kr;
}
