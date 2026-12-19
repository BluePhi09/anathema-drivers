/* SPDX-License-Identifier: MIT */
/* What libdrm and RADV call on macOS where Linux has a /dev/dri node: file descriptors, ioctl, mmap and munmap, carried to
 * AnathemaRadeon.kext (AnathemaRadeonUser.h). A descriptor from andrm_open is a real one (/dev/null) that stands for a
 * connection, so it cannot collide with the program's files; it must be duplicated and closed with the calls here. andrm_mmap,
 * andrm_munmap, andrm_dup and andrm_close pass anything that is not theirs to the system calls.
 * shortcut: a connection does not survive fork(); Vulkan does not allow using a device in the child anyway. */
#ifndef ANATHEMA_ANDRM_H
#define ANATHEMA_ANDRM_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "AnathemaRadeonUser.h"

#ifdef __cplusplus
extern "C" {
#endif
#define ANDRM_RENDER_NODE "anathema:render"	/* the path the one device reports */

/* andrm.c is built into libdrm, which hides its symbols by default */
#pragma GCC visibility push(default)

int andrm_open(void);				/* a descriptor, or -1 and errno (ENODEV: no kext, or its gate is shut) */
int andrm_is(int fd);
int andrm_dup(int fd);
int andrm_close(int fd);
int andrm_info(int fd, struct anradeon_info *info);
int andrm_ioctl(int fd, unsigned long cmd, void *arg);	/* as ioctl(2) on a DRM node, errno in Darwin's numbers */
void *andrm_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset);
int andrm_munmap(void *addr, size_t len);
#pragma GCC visibility pop
#ifdef __cplusplus
}
#endif
#endif
