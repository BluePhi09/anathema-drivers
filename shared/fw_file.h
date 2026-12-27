/* SPDX-License-Identifier: MIT */
/*
 * fw_file: firmware as files in the installed system instead of megabytes in every kernel collection.
 *
 * A driver asks anx_fw_need() for every file its card wants, before it touches the card. If one is not in memory, the
 * driver's start() gives up as it does without firmware, and calls anxFwAwait(). A thread then waits for the files
 * (the Data volume comes later than the drivers, and the companion app may fetch them days later), checks size and
 * SHA-256 against the table the kext was built with, keeps them in memory until the kext is unloaded and has the card matched again: the
 * next start() finds them. So nothing in a driver waits, and no lock is held while a disk is read.
 * While files are missing, the card's IOPCIDevice has the property AnathemaFirmwareMissing with their names.
 */
#ifndef ANX_FW_FILE_H
#define ANX_FW_FILE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct anx_fw_pin {
	const char *name;
	uint32_t size;
	uint8_t sha256[32];
};

#ifdef __cplusplus
extern "C" {
#endif
/* fw_pins.py makes both */
extern const char anx_fw_dir[];
extern const struct anx_fw_pin anx_fw_pins[];

/* the file's place in the table, -1: no such file */
int anx_fw_pin_index(const char *name);
/* 0 or why these bytes are not the file: 1 size, 2 hash */
int anx_fw_check(int pin, const uint8_t *data, size_t len);
void anx_fw_sha256(const uint8_t *data, size_t len, uint8_t out[32]);

/* a file already in memory, which stays there unchanged as long as the kext does; false: not there */
bool anx_fw_get(const char *name, const uint8_t **data, size_t *len);
/* true: all of them are in memory. false: the missing ones are noted for anxFwAwait() */
bool anx_fw_need(const char *const *names, unsigned count);
/* from the kext's stop routine, when no object of the driver is left: ends the waiting threads and frees the files */
void anxFwStop(void);
/* before it, from a stop routine that can refuse: asks the threads to end; false: one is still busy after MS, and they go on */
bool anxFwIdle(uint32_t ms);
#ifdef __cplusplus
}
#ifdef KERNEL
class IOService;
/* after a start() that failed, on the same thread: if its anx_fw_need() found files missing, wait for them and register
 * `nub` again. Each card waits for its own files only, whatever another one lacks; true: somebody waits */
bool anxFwAwait(IOService *nub, const char *driver);
/* `nub` is inactive (from its stop()): returns once no thread waits for it or holds it any more */
void anxFwGone(IOService *nub);
/* `nub` is matched again after MS, by a thread that ends as those above do (start_again.h); FIRST is called just before */
bool anxFwLater(IOService *nub, uint32_t ms, void (*first)(void) = nullptr);
static const char kAnxStartTries[] = "AnathemaStartTries";      /* on the card: how often start_again.h has tried */
#endif
#endif
#endif
