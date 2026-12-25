// SPDX-License-Identifier: MIT
#pragma once
class IOPCIDevice;
class IOService;
bool hswDeskMay(IOPCIDevice *pci, const volatile bool *stop);   // reads the record, writes "trying"; waits for the disk. stop: ends the wait
void hswDeskFailed(const char *why);                            // the chip failed before it was offered
void hswDeskOffered();                                          // after hswGpuPublish: lets WindowServer through and watches
void hswDeskEnd();
IOService *hswDeskScreen();             // AnathemaFB on the same device, retained, or null
