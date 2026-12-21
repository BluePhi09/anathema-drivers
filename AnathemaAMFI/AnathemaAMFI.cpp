// AnathemaAMFI: starts the registration of policy.c's dyld launch policy once, when IOResources appears. (Its
// Quarantine stand-in is gone: Apple's own Quarantine.kext runs on AnathemaSandbox.)
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>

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
