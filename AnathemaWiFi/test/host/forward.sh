#!/bin/sh
# forward.sh DIR: headers under DIR that lead every kernel include of the backends to kit.h
set -e
kit=$(cd "$(dirname "$0")" && pwd)/kit.h
for h in pexpert/pexpert.h IOKit/IOLib.h IOKit/IOService.h IOKit/IOWorkLoop.h IOKit/IOInterruptEventSource.h IOKit/IOTimerEventSource.h \
	IOKit/IOBufferMemoryDescriptor.h IOKit/IODMACommand.h IOKit/IOLocks.h IOKit/IOMessage.h IOKit/IOPlatformExpert.h IOKit/IODeviceTreeSupport.h IOKit/pwr_mgt/RootDomain.h \
	IOKit/pci/IOPCIDevice.h kern/thread.h kern/clock.h sys/random.h libkern/OSAtomic.h; do
	mkdir -p "$1/$(dirname "$h")"
	echo "#include \"$kit\"" > "$1/$h"
done
