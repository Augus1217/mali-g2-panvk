/*
 * Copyright (C) 2026 Mali G2 PanVK contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_G2_BINCACHE_H
#define PANVK_G2_BINCACHE_H

#include <stdbool.h>
#include <stdint.h>

#include "util/mesa-blake3.h"

struct pan_shader_info;
struct panvk_g2_bincache;
struct util_dynarray;

/* NULL when it is off. The other functions take NULL. */
struct panvk_g2_bincache *panvk_g2_bincache_create(void);
void panvk_g2_bincache_destroy(struct panvk_g2_bincache *cache);

/* Returns true and fills binary and info if this was compiled before. Otherwise the caller compiles
 * and has to call panvk_g2_bincache_put(). */
bool panvk_g2_bincache_get(struct panvk_g2_bincache *cache, const blake3_hash key,
                           struct util_dynarray *binary, struct pan_shader_info *info);
void panvk_g2_bincache_put(struct panvk_g2_bincache *cache, const blake3_hash key,
                           const struct util_dynarray *binary,
                           const struct pan_shader_info *info);

#endif
