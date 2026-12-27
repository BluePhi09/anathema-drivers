/*
 * An unload by hand that is refused must change nothing. The kernel ends a driver's objects and takes its personalities
 * out of the catalogue first, and only then sees whether another program still holds one of the objects (seen: Apple's
 * systemstats, on a system without a desktop, holds every bus and controller it was told of). The kext then stays in
 * memory and the card is left without a driver. So the personalities are kept, and a pause after the bus object ended
 * they are given back and the card is matched again. An unload that is accepted ends the pause (anxFwStop()).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */
#pragma once
#include <IOKit/IOCatalogue.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSOrderedSet.h>
#include <libkern/c++/OSString.h>
#include "../../shared/fw_file.h"

static const uint32_t kAnxOfferAgainMs = 5000;  /* an unload was over after 3 to 4 s at most */
static OSArray *volatile gAnxPersonalities;

/* from the bus object's start(): that the kernel matched it says that the personalities are there now */
static void anxKeepPersonalities(const char *kext)
{
	if (gAnxPersonalities)
		return;
	OSDictionary *ours = OSDictionary::withCapacity(1);
	OSString *id = OSString::withCString(kext);
	OSArray *keep = OSArray::withCapacity(8);
	if (ours && id && keep) {
		SInt32 generation;
		ours->setObject(gIOModuleIdentifierKey, id);
		OSOrderedSet *found = gIOCatalogue->findDrivers(ours, &generation);
		for (unsigned i = 0; found && i < found->getCount(); i++)
			keep->setObject(found->getObject(i));
		OSSafeReleaseNULL(found);
		if (keep->getCount() && OSCompareAndSwapPtr(nullptr, keep, (void *volatile *)&gAnxPersonalities))
			keep = nullptr;         /* two cards may start at the same time */
	}
	OSSafeReleaseNULL(keep);
	OSSafeReleaseNULL(id);
	OSSafeReleaseNULL(ours);
}

static void anxGiveBackPersonalities(void)
{
	IOLog("AnxWiFi80211: still in memory after the driver was taken off the card: starting it again\n");
	if (gAnxPersonalities)
		gIOCatalogue->addDrivers(gAnxPersonalities, true);      /* those that are there already are left out */
}

/* from the bus object's stop(); a card that is pulled out is inactive and gets no driver */
static void anxOfferAgain(IOService *card)
{
	if (!card->isInactive() && !anxFwLater(card, kAnxOfferAgainMs, anxGiveBackPersonalities))
		IOLog("AnxWiFi80211: if this unload is refused the card stays without its driver\n");
}

/* from the kext's stop routine, after anxFwStop(): nobody uses them any more */
extern "C" void anxForgetPersonalities(void)
{
	OSArray *a = gAnxPersonalities;
	gAnxPersonalities = nullptr;
	OSSafeReleaseNULL(a);
}
