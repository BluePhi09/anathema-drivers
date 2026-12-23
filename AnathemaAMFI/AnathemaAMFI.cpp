// AnathemaAMFI: starts the registration of policy.c's dyld launch policy once, when IOResources appears. (Its
// Quarantine stand-in is gone: Apple's own Quarantine.kext runs on AnathemaSandbox.)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <libkern/c++/OSUnserialize.h>
#include <libkern/c++/OSDictionary.h>

extern "C" int anx_amfi_register(void);

class AnathemaAMFI : public IOService {
    OSDeclareDefaultStructors(AnathemaAMFI)
public:
    bool start(IOService *provider) override;
};

OSDefineMetaClassAndStructors(AnathemaAMFI, IOService)

bool AnathemaAMFI::start(IOService *provider) {
    if (!IOService::start(provider)) {
        return false;
    }
    // on its own thread (policy.c says why); the thread logs the result
    if (int e = anx_amfi_register()) {
        IOLog("AnathemaAMFI: no thread to register the dyld policy (%d)\n", e);
    }
    // stays attached either way: a registered policy must never be unloaded
    registerService();
    return true;
}

// AppleKeyStore asks AMFI whether the process calling its user client holds an entitlement, through this method of
// Apple's AMFI kext. AMFI is codeless in our collection, so without a definition the link sends the call to the
// "xor eax, eax; ret" stub, nothing is ever held, and every privileged selector answers 0xe00002c1
// (kIOReturnNotPrivileged): no keybag, no unlock at login. The answer here is the kernel's own entitlement query for
// the calling task, so it is exactly what our AMFI interface answers (amfi_rules.c): what the
// program declares, and the key bag keys only for platform code (our trust cache). A credential that is not the
// calling thread's is never answered yes: there is no process to ask about.
class AppleMobileFileIntegrity {
public:
    static int AMFIEntitlementGetBool(struct ucred *cred, const char *key, bool *out);
};

static volatile SInt32 anx_aks_logged;

int AppleMobileFileIntegrity::AMFIEntitlementGetBool(struct ucred *cred, const char *key, bool *out) {
    if (!out) {
        return EINVAL;
    }
    *out = false;
    if (!key) {
        return EINVAL;
    }
    const bool caller = cred && cred == kauth_cred_get();
    if (caller) {
        OSObject *v = IOUserClient::copyClientEntitlement(current_task(), key);
        *out = v == kOSBooleanTrue;
        if (v) {
            v->release();
        }
    }
    // the first answers go to the log, so a boot shows which daemons asked for what
    if (OSIncrementAtomic(&anx_aks_logged) < 48) {
        IOLog("AnathemaAMFI: AMFIEntitlementGetBool %s pid %d %s\n", key, proc_selfpid(),
              !caller ? "not the caller's credential: no" : *out ? "held" : "not held");
    }
    return 0;
}

// amfi_rules.c's entitlement object query (interface slot 0x1e8): the value of `key` in the program's XML entitlements
// (n bytes, not terminated), as the object OSUnserializeXML makes of it, retained for the caller; 0 if there is none.
extern "C" void *anx_xml_copy_value(const char *xml, size_t n, const char *key) {
    char *buf = (char *)IOMallocData(n + 1);
    if (!buf) {
        return nullptr;
    }
    memcpy(buf, xml, n);
    buf[n] = 0;
    OSObject *obj = OSUnserializeXML(buf, n + 1);
    IOFreeData(buf, n + 1);
    if (!obj) {
        return nullptr;
    }
    OSDictionary *dict = OSDynamicCast(OSDictionary, obj);
    OSObject *v = dict ? dict->getObject(key) : nullptr;
    if (v) {
        v->retain();
    }
    obj->release();
    return v;
}
