// accelkeep.h: the record of accelstate.h on the disk. NVClean and AnathemaHSW build accelkeep.cpp, each with a file of its own.
// SPDX-License-Identifier: MIT
#ifndef NVCLEAN_ACCELKEEP_H
#define NVCLEAN_ACCELKEEP_H
#include <stddef.h>
#include <stdint.h>
#include "accelstate.h"
// The desktop on the card, from start to start (accelstate.h). why: the reason the record has, or gets.
enum { kAccelUse, kAccelRests, kAccelStaysOff, kAccelNoRecord, kAccelNotWanted };
// want: the desktop is to be drawn on the card. *card: what to do with the card itself (AccelCard).
int persist_accel_start(bool want, bool force, const char *cardId, int *card, char *why, size_t size);
void persist_accel_card(bool late, bool write);     // the card's start is over, or ran into the time limit
void persist_accel_result(bool good, const char *why);
void accel_no_picture_log(AccelWait verdict, uint64_t waited, uint64_t limit, uint64_t firstOpen, const AccelJobs &jobs);
void persist_accel_slow(const char *why);           // no picture in time, and nothing against the card (accelSlow)
void persist_accel_lost(const char *why, bool shown);       // the card stopped answering under the desktop; shown: after its first picture
void persist_accel_server(bool there, bool some);      // WindowServer draws on the card, or is gone (accelServerThere)
struct vfs_context;
struct vfs_context *persist_context(void);                // the driver's: a context once the Data volume can be written, or null
void persist_field(const char *rec, const char *key, char *out, size_t size);       // "key value" lines
#endif
