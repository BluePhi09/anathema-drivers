/* SPDX-License-Identifier: MIT */
/* Stands where drm-kmod has a header of this name under GPL-2.0-or-later (build.py OWN_HEADERS). Written from its one user,
 * amdgpu_gem.c, and the types of struct drm_gem_object_funcs, not from that file. The functions are in xkpi_amdgpu.c. */
#pragma once
#include <linux/kernel.h>
#include <drm/drm_gem.h>
#include <drm/ttm/ttm_bo.h>
struct iosys_map;
struct vm_area_struct;
int drm_gem_ttm_mmap(struct drm_gem_object *gem, struct vm_area_struct *vma);
int drm_gem_ttm_vmap(struct drm_gem_object *gem, struct iosys_map *map);
void drm_gem_ttm_vunmap(struct drm_gem_object *gem, struct iosys_map *map);
