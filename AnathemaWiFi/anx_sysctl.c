/*
 * Runtime control of the Ethernet-style front end through sysctl, so a network can be scanned, joined, switched
 * and left without a reboot and without a custom tool (the stock /usr/sbin/sysctl works):
 *     sysctl net.anxwifi.status                    link state, network, channel, RSSI, counters
 *     sudo sysctl -w net.anxwifi.scan=1            start a scan; read net.anxwifi.scan for the results
 *     sudo sysctl -w net.anxwifi.psk=PASS net.anxwifi.ssid=NAME     join (psk "-" for an open network)
 *     sudo sysctl -w net.anxwifi.wpa3=1                             before it: with WPA3
 *     sudo sysctl -w net.anxwifi.ssid=-            leave the network and stop rejoining
 *     sudo sysctl -w net.anxwifi.power=0|1         power the card off (firmware stopped) or on (and rejoin)
 * Writes need root, unless the boot-arg anxwifi_ctl_anybody=1 lets any local user write (for images where sudo
 * cannot be used; it relaxes a permission check, so it is off by default, and the driver logs a warning when it is
 * on). The passphrase is write-only (a read says only whether one is set), applies to the next join, and is wiped
 * here once that join is accepted.
 * The oids carry CTLFLAG_ANYBODY so the handlers, not sysctl, make that decision.
 * This file is C because the sysctl declaration macros are; the controller is reached through the anx_ctl_* hooks.
 *
 * Concurrency: a handler runs on the thread of whichever process called sysctl(2), and the oids are
 * CTLFLAG_LOCKED (we do the locking; the kernel's global sysctl mutex is not taken), so any two can run at once. The state they
 * share is anx_psk and anx_ssid, guarded by anx_lock. The lock is a mutex and is held only to copy those two
 * small buffers: never across a copy to or from user memory, and never across anx_ctl_join(), which waits for
 * the controller's work loop and can take seconds while the card is powered on or off there. Text for status and
 * scan is built in a buffer of the request's own.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#include <sys/types.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <string.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>

/* implemented in AnathemaWiFi.cpp */
extern int anx_ctl_status(char *buf, size_t len);
extern int anx_ctl_scan_results(char *buf, size_t len);
extern int anx_ctl_scan_start(void);
extern int anx_ctl_join(const char *ssid, const char *psk);
extern int anx_ctl_power(int on);
extern int anx_ctl_powered(void);
extern int anx_ctl_mac(char *buf, size_t len);
extern int anx_ctl_set_mac(const char *text);
extern int anx_ctl_country(char *buf, size_t len);
extern int anx_ctl_set_country(const char *text);

enum { ANX_OUT_LEN = 16384 };    /* status and scan text: too big for the stack, so allocated per request */

static int anx_anybody;         /* set before the oids are registered, then only read */
static IOLock *anx_lock;        /* guards anx_psk and anx_ssid; allocated before the oids exist, freed after */
static char anx_psk[80];
int anx_ctl_wpa3;              /* the next join asks for WPA3, and never settles for less on a network that has only that */
static char anx_ssid[40];

static int anx_may_write(void)
{
	return anx_anybody || kauth_cred_issuser(kauth_cred_get());
}

/* status or scan text to the caller, from a buffer no other request shares */
static int anx_out_text(struct sysctl_req *req, int (*fill)(char *, size_t))
{
	char *out = IOMallocZero(ANX_OUT_LEN);
	int e;
	if (!out)
		return ENOMEM;
	fill(out, ANX_OUT_LEN);
	e = SYSCTL_OUT(req, out, strnlen(out, ANX_OUT_LEN - 1) + 1);
	IOFree(out, ANX_OUT_LEN);
	return e;
}

static int anx_sysctl_status(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	(void)oidp; (void)arg1; (void)arg2;
	return anx_out_text(req, anx_ctl_status);
}

static int anx_sysctl_scan(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	(void)oidp; (void)arg1; (void)arg2;
	if (req->newptr) {
		int v = 0, e;
		if (!anx_may_write())
			return EPERM;
		if (req->newlen > sizeof v)
			return EINVAL;
		if ((e = SYSCTL_IN(req, &v, req->newlen)) != 0)
			return e;
		if (anx_ctl_scan_start() != 0)
			return EBUSY;
	}
	return anx_out_text(req, anx_ctl_scan_results);
}

static int anx_sysctl_psk(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	(void)arg1; (void)arg2;
	if (!req->newptr) {
		IOLockLock(anx_lock);
		int set = anx_psk[0] != 0;
		IOLockUnlock(anx_lock);
		return SYSCTL_OUT(req, set ? "(set)" : "", set ? 6 : 1);
	}
	if (!anx_may_write())
		return EPERM;
	if (req->newlen >= sizeof anx_psk)
		return EINVAL;
	char tmp[sizeof anx_psk];
	bzero(tmp, sizeof tmp);
	int e = SYSCTL_IN(req, tmp, req->newlen);
	if (e)
		return e;
	IOLockLock(anx_lock);
	memcpy(anx_psk, tmp, sizeof anx_psk);
	IOLockUnlock(anx_lock);
	bzero(tmp, sizeof tmp);
	(void)oidp;
	return 0;
}

static int anx_sysctl_ssid(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	char tmp[sizeof anx_ssid];
	(void)oidp; (void)arg1; (void)arg2;
	if (req->newptr) {
		char psk[sizeof anx_psk];
		if (!anx_may_write())
			return EPERM;
		if (req->newlen >= sizeof anx_ssid)
			return EINVAL;
		bzero(tmp, sizeof tmp);
		int e = SYSCTL_IN(req, tmp, req->newlen);
		if (e)
			return e;
		/* the join runs on a snapshot of the passphrase, with the lock dropped: see the top of the file */
		IOLockLock(anx_lock);
		memcpy(psk, anx_psk, sizeof psk);
		IOLockUnlock(anx_lock);
		int r = anx_ctl_join(tmp, (psk[0] && strcmp(psk, "-") != 0) ? psk : "");
		if (r == 0) {
			IOLockLock(anx_lock);
			/* the controller keeps its own copy for rejoining. A passphrase written while this join ran is not
			 * the one it used: that one is for the next join and stays */
			if (memcmp(anx_psk, psk, sizeof psk) == 0)
				bzero(anx_psk, sizeof anx_psk);
			memcpy(anx_ssid, tmp, sizeof anx_ssid);
			IOLockUnlock(anx_lock);
		}
		bzero(psk, sizeof psk);
		if (r != 0)
			return EBUSY;
	}
	IOLockLock(anx_lock);
	memcpy(tmp, anx_ssid, sizeof tmp);
	IOLockUnlock(anx_lock);
	return SYSCTL_OUT(req, tmp, strnlen(tmp, sizeof tmp - 1) + 1);
}

static int anx_sysctl_power(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	(void)oidp; (void)arg1; (void)arg2;
	int v = anx_ctl_powered(), e;
	if ((e = SYSCTL_OUT(req, &v, sizeof v)) != 0 || !req->newptr)
		return e;
	if (!anx_may_write())
		return EPERM;
	if ((e = SYSCTL_IN(req, &v, sizeof v)) != 0)
		return e;
	return anx_ctl_power(v != 0) == 0 ? 0 : EIO;
}

static int anx_sysctl_mac(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	char tmp[32];
	(void)oidp; (void)arg1; (void)arg2;
	if (req->newptr) {
		int e;
		if (!anx_may_write())
			return EPERM;
		if (req->newlen >= sizeof tmp)
			return EINVAL;
		bzero(tmp, sizeof tmp);
		if ((e = SYSCTL_IN(req, tmp, req->newlen)) != 0)
			return e;
		if ((e = anx_ctl_set_mac(tmp)) != 0)
			return e;
	}
	anx_ctl_mac(tmp, sizeof tmp);
	return SYSCTL_OUT(req, tmp, strlen(tmp) + 1);
}

static int anx_sysctl_country(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
	char tmp[8];
	(void)oidp; (void)arg1; (void)arg2;
	if (req->newptr) {
		int e;
		if (!anx_may_write())
			return EPERM;
		if (req->newlen >= sizeof tmp)
			return EINVAL;
		bzero(tmp, sizeof tmp);
		if ((e = SYSCTL_IN(req, tmp, req->newlen)) != 0)
			return e;
		if ((e = anx_ctl_set_country(tmp)) != 0)
			return e;
	}
	anx_ctl_country(tmp, sizeof tmp);
	return SYSCTL_OUT(req, tmp, strlen(tmp) + 1);
}

SYSCTL_DECL(_net);
SYSCTL_NODE(_net, OID_AUTO, anxwifi, CTLFLAG_RW | CTLFLAG_LOCKED, 0, "Anathema Wi-Fi");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, 0, 0, anx_sysctl_status,
    "A", "link status");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, scan, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, anx_sysctl_scan,
    "A", "write 1 to scan; read the results");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, psk, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, anx_sysctl_psk,
    "A", "passphrase for the next join (\"-\": open)");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, power, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0,
    anx_sysctl_power, "I", "card powered (write 0 or 1)");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, mac, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, anx_sysctl_mac,
    "A", "station address (write xx:xx:xx:xx:xx:xx, \"random\" or \"perm\" while not joined)");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, ssid, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, anx_sysctl_ssid,
    "A", "network to join (\"-\": leave)");
SYSCTL_INT(_net_anxwifi, OID_AUTO, wpa3, CTLFLAG_RW | CTLFLAG_LOCKED, &anx_ctl_wpa3, 0, "1: join with WPA3, where the card can (root)");
SYSCTL_PROC(_net_anxwifi, OID_AUTO, country, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0,
    anx_sysctl_country, "A", "country for the radio rules (two letters; \"00\": none known, the strictest)");

/* 0, or ENOMEM with nothing registered. Called once, from the controller's start(). */
int anx_sysctl_register(const char *ssid, int anybody)
{
	anx_lock = IOLockAlloc();
	if (!anx_lock)
		return ENOMEM;
	anx_anybody = anybody;
	if (ssid)
		strlcpy(anx_ssid, ssid, sizeof anx_ssid);
	sysctl_register_oid(&sysctl__net_anxwifi);
	sysctl_register_oid(&sysctl__net_anxwifi_status);
	sysctl_register_oid(&sysctl__net_anxwifi_scan);
	sysctl_register_oid(&sysctl__net_anxwifi_psk);
	sysctl_register_oid(&sysctl__net_anxwifi_ssid);
	sysctl_register_oid(&sysctl__net_anxwifi_power);
	sysctl_register_oid(&sysctl__net_anxwifi_mac);
	sysctl_register_oid(&sysctl__net_anxwifi_country);
	sysctl_register_oid(&sysctl__net_anxwifi_wpa3);
	return 0;
}

void anx_sysctl_unregister(void)
{
	sysctl_unregister_oid(&sysctl__net_anxwifi_wpa3);
	sysctl_unregister_oid(&sysctl__net_anxwifi_country);
	sysctl_unregister_oid(&sysctl__net_anxwifi_mac);
	sysctl_unregister_oid(&sysctl__net_anxwifi_power);
	sysctl_unregister_oid(&sysctl__net_anxwifi_ssid);
	sysctl_unregister_oid(&sysctl__net_anxwifi_psk);
	sysctl_unregister_oid(&sysctl__net_anxwifi_scan);
	sysctl_unregister_oid(&sysctl__net_anxwifi_status);
	sysctl_unregister_oid(&sysctl__net_anxwifi);
	/* no handler can be entered from here on (the controller goes away next and relies on the same thing), so the
	 * lock has no user left */
	bzero(anx_psk, sizeof anx_psk);
	IOLockFree(anx_lock);
	anx_lock = NULL;
}
