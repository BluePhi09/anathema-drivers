/* SPDX-License-Identifier: MIT */
#ifndef XKPI_SLEEP_H
#define XKPI_SLEEP_H
/* xkpi_sleep.c, for the kext (AnathemaRadeon.cpp), the driver's own files and the tests */
struct amdgpu_device;
#ifdef __cplusplus
extern "C" {
#endif
int xkpi_awake_call(int (*fn)(void *), void *arg, int wait);
void xkpi_awake_open(void);
int xkpi_sleep(struct amdgpu_device *adev, int power_off);
int xkpi_wake(void);
int xkpi_pc_sleeps(int power_off);	/* xkpi_amdgpu.c: xkpi_sleep with the kext's device; ENXIO: there is none */
#ifdef __cplusplus
}
#endif
#endif
