// AppleGraphicsDeviceControl, reconstructed from the KDK 26B131 kext (com.apple.AppleGraphicsDeviceControl
// 8.1.12) for subclassing: it adds to IOService one pure virtual vendor hook (vtable slot 266, 0x850), then
// vendor_doDeviceAttribute (267, which calls the hook with the client's task) and 8 reserved slots.
// Instance size 0x110. Only the layout and the exported symbols matter; the hook's name is ours.
#pragma once
#include <IOKit/IOService.h>

struct AGDCClientState_t;

class AppleGraphicsDeviceControl : public IOService {
	OSDeclareAbstractStructors(AppleGraphicsDeviceControl)
public:
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
	bool terminate(IOOptionBits options = 0) override;
	IOReturn message(UInt32 type, IOService *provider, void *argument = 0) override;
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
	                       IOUserClient **handler) override;
	// slot 266: the vendor answers device attributes here
	virtual IOReturn vendorDeviceAttribute(uint32_t attribute, unsigned long *in, unsigned long inSize,
	                                       unsigned long *out, unsigned long *outSize, void *task) = 0;
	// slot 267
	virtual IOReturn vendor_doDeviceAttribute(unsigned int attribute, unsigned long *in, unsigned long inSize,
	                                          unsigned long *out, unsigned long *outSize, AGDCClientState_t *state);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 0);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 1);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 2);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 3);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 4);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 5);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 6);
	OSMetaClassDeclareReservedUnused(AppleGraphicsDeviceControl, 7);
private:
	uint8_t agdcPrivate[0x110 - sizeof(IOService)];
};
