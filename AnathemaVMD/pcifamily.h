/* Our own minimal declarations of two classes IOPCIFamily exports (names and types only). The sizes are compared at run time. */
#pragma once
#include <IOKit/IOService.h>
/* The SDK's IOPM.h leaves these three out; xnu's published source has them. The class size check at run time covers a mistake. */
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
typedef uint64_t IOPMDriverAssertionID;
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/pci/IOPCIBridge.h>
class IOPCIHostBridge : public IOPCIBridge {
	OSDeclareDefaultStructors(IOPCIHostBridge);
public:
	virtual bool start(IOService *provider) override;
	virtual void free(void) override;
	virtual IOService *probe(IOService *provider, SInt32 *score) override;
	virtual bool configure(IOService *provider) override;
	IOService *bridgeData;
	uint32_t _domainId;
protected:
	virtual IOReturn setLinkSpeed(tIOPCILinkSpeed, bool) override { return kIOReturnUnsupported; }
	virtual IOReturn getLinkSpeed(tIOPCILinkSpeed *) override { return kIOReturnUnsupported; }
private:
	IONotifier *_publishNotifier;
};
#include <IOKit/IOInterruptController.h>
#include <IOKit/IORangeAllocator.h>
class IOPCIMessagedInterruptController : public IOInterruptController {
	OSDeclareDefaultStructors(IOPCIMessagedInterruptController);
protected:
	SInt32 _vectorBase;
	UInt32 _vectorCount, _parentOffset;
	IORangeAllocator *_messagedInterruptsAllocator;
public:
	virtual IOReturn registerInterrupt(IOService *, int, void *, IOInterruptHandler, void *) override;
	virtual IOReturn unregisterInterrupt(IOService *, int) override;
	virtual IOReturn getInterruptType(IOService *, int, int *) override;
	virtual IOReturn enableInterrupt(IOService *, int) override;
	virtual IOReturn disableInterrupt(IOService *, int) override;
	virtual IOReturn handleInterrupt(void *, IOService *, int) override;
	bool init(UInt32 numVectors, UInt32 baseVector, uint32_t domainId = 0);
	virtual void initVector(IOInterruptVectorNumber, IOInterruptVector *) override;
	virtual int getVectorType(IOInterruptVectorNumber, IOInterruptVector *) override;
	virtual bool vectorCanBeShared(IOInterruptVectorNumber, IOInterruptVector *) override;
	virtual void enableVector(IOInterruptVectorNumber, IOInterruptVector *) override;
	virtual void disableVectorHard(IOInterruptVectorNumber, IOInterruptVector *) override;
	virtual bool addDeviceInterruptProperties(IORegistryEntry *, UInt32, UInt32, SInt32 *);
	virtual void deallocateInterrupt(UInt32);
	virtual uint32_t getDeviceMSILimit(IOPCIDevice *, uint32_t);
protected:
	virtual bool allocateInterruptVectors(IOService *, uint32_t, IORangeScalar *);
private:
	uint32_t _domainId;
};
