/*
 * Copyright 2026 mali-g2-project
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "panvk_g2_interp.h"
#include "frayxel/include/frayxel_vk.h"

struct g2_frayxel {
   FxVulkan *context;
   VkImage output[FXVK_SLOT_COUNT];
   VkDeviceMemory memory[FXVK_SLOT_COUNT];
   VkQueryPool queries;
   VkQueue queue;
   unsigned over_budget;
};

void panvk_g2_fx_destroy(struct g2_frayxel *fx, VkDevice device);
const char *panvk_g2_fx_record(struct g2_frayxel *fx, VkDevice device, VkCommandBuffer cmd,
                               unsigned slot, VkFence fence, VkExtent2D size, VkFormat format,
                               VkImage previous, VkImage current, VkImage spare);
void panvk_g2_fx_stats(struct g2_frayxel *fx, VkDevice device, unsigned slot, struct g2_interp_stats *stats);
