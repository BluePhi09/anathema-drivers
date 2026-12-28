#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSArray.h>
#include "anathema_kernel_services.h"

struct aks_device {
	IOPCIDevice *pci;
	IOWorkLoop *workLoop;
	OSArray *maps;
};
