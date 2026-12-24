/* screen.h: who may open what, as the kernel asks its policies before a driver's newUserClient */
#include <stdio.h>
#include <string.h>
static const char *cls;                       /* what the service is */
static unsigned int uid;
unsigned int kauth_cred_getuid(void *cred) { (void)cred; return uid; }
void *cast(const char *name, const void *o) __asm("__ZN11OSMetaClass21checkMetaCastWithNameEPKcPK15OSMetaClassBase");
void *cast(const char *name, const void *o) { return strcmp(cls, "IOFramebuffer") == 0 && strcmp(name, cls) == 0 ? (void *)(size_t)o : 0; }
#include "../screen.h"

int main(void)
{
    static const struct { const char *cls; unsigned int uid, type; int refused; } t[] = {
        {"IOFramebuffer", 501, 0, 1}, {"IOFramebuffer", 4294967294u, 0, 1}, {"IOFramebuffer", 88, 0, 0}, {"IOFramebuffer", 0, 0, 0},
        {"IOFramebuffer", 501, 1, 0},         /* the shared connection: the pointer's memory, given out only beside WindowServer's own */
        {"IOHIDSystem", 501, 0, 0},           /* type 0 of everything else is none of its business */
    };
    int bad = 0, cred = 0, service = 0;
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        cls = t[i].cls; uid = t[i].uid;
        int got = anx_screen_check_open(&cred, &service, t[i].type) != 0;
        if (got != t[i].refused) bad++, printf("FAIL %s uid %u type %u: %s\n", cls, uid, t[i].type, got ? "refused" : "allowed");
    }
    if (!bad) printf("screen: %zu cases ok\n", sizeof t / sizeof *t);
    return bad != 0;
}
