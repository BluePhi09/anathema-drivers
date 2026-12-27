// SPDX-License-Identifier: MIT
// The made-up controllers of fake.h for shell.cpp. A file of its own: fake.h has a Host and a Usb1 of its own.
#define Host ModelHost
#define Usb1 ModelUsb1
#include "fake.h"
static Host *m; static FakeDev *dev;
void modelNew(bool ohci) { delete m; m = new Host(ohci); }
uint8_t *modelPool(uint32_t *pa) { *pa = m->pa; return m->pool; }
uint32_t modelRead(unsigned reg, unsigned w) { return m->read(reg, w); }
void modelWrite(unsigned reg, unsigned w, uint32_t v) { m->write(reg, w, v); }
void modelMaster(bool on) { m->dma = on; }
void modelTick() { m->tick(); }
uint64_t modelNow() { return m->now; }
// OHCI: a report waits for the driver's thread, the filter has switched the interrupts off meanwhile
bool modelWaits() { return !m->ohci || (!(m->r[OHCI_INTERRUPT_ENABLE] & OHCI_MIE) && (m->r[OHCI_INTERRUPT_STATUS] & OHCI_WDH)); }
bool modelLine() { return m->ohci ? (m->r[OHCI_INTERRUPT_ENABLE] & OHCI_MIE) && (m->r[OHCI_INTERRUPT_STATUS] & m->r[OHCI_INTERRUPT_ENABLE] & 0x7fffffff) : (m->sts & 3) && m->intr; }
bool modelRuns() { return m->ohci ? (m->r[OHCI_CONTROL] & 0xc0) == 0x80 : m->cmd & 1; }
void modelPlug() { dev = FakeDev::make("kbd", true); m->plug(1, dev); }
void modelUnplug() { m->unplug(1); }
void modelKey(uint8_t k) { dev->in.push_back(Bytes { 0, 0, k, 0, 0, 0, 0, 0 }); }
