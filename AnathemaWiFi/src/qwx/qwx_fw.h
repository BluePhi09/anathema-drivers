/*
 * qwx_fw.h: Qualcomm's firmware files, embedded at build time by fw_blob.py (never in the source tree).
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef QWX_FW_H
#define QWX_FW_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
struct qwx_fw_image {
	const char *name;		/* "wcn6855-hw2.1/amss" */
	const uint8_t *data;
	size_t len;
};
extern const struct qwx_fw_image qwx_fw_images[];	/* the last has no name */
#ifdef __cplusplus
}
#endif
#endif
