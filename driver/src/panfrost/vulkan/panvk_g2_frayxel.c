/*
 * Copyright 2026 mali-g2-project
 * SPDX-License-Identifier: MIT
 */

#include "panvk_g2_frayxel.h"
#include "vk_device.h"
#include "vk_physical_device.h"
#include "util/log.h"

void panvk_fx_dispatch(const struct vk_device_dispatch_table *,
                       const struct vk_physical_device_dispatch_table *);

void
panvk_g2_fx_destroy(struct g2_frayxel *fx, VkDevice device)
{
   VK_FROM_HANDLE(vk_device, dev, device);
   const struct vk_device_dispatch_table *t = &dev->dispatch_table;
   panvk_fx_dispatch(t, &dev->physical->dispatch_table);
   fxDestroyVulkan(fx->context);
   t->DestroyQueryPool(device, fx->queries, NULL);
   for (unsigned i = 0; i < FXVK_SLOT_COUNT; i++) {
      t->DestroyImage(device, fx->output[i], NULL);
      t->FreeMemory(device, fx->memory[i], NULL);
   }
   *fx = (struct g2_frayxel){0};
}

static bool
make_output(struct g2_frayxel *fx, VkDevice device, unsigned i, VkExtent2D size)
{
   VK_FROM_HANDLE(vk_device, dev, device);
   const struct vk_device_dispatch_table *t = &dev->dispatch_table;
   const VkImageCreateInfo image = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {size.width, size.height, 1},
      .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
      .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
   };
   if (t->CreateImage(device, &image, NULL, &fx->output[i]) != VK_SUCCESS)
      return false;
   VkMemoryRequirements req;
   t->GetImageMemoryRequirements(device, fx->output[i], &req);
   VkPhysicalDeviceMemoryProperties props;
   dev->physical->dispatch_table.GetPhysicalDeviceMemoryProperties(
      vk_physical_device_to_handle(dev->physical), &props);
   for (unsigned j = 0; j < props.memoryTypeCount; j++) {
      if (!(req.memoryTypeBits & (1u << j)) ||
          !(props.memoryTypes[j].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         continue;
      const VkMemoryAllocateInfo alloc = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = req.size, .memoryTypeIndex = j,
      };
      return t->AllocateMemory(device, &alloc, NULL, &fx->memory[i]) == VK_SUCCESS &&
             t->BindImageMemory(device, fx->output[i], fx->memory[i], 0) == VK_SUCCESS;
   }
   return false;
}

static void
transition(const struct vk_device_dispatch_table *t, VkCommandBuffer cmd, VkImage image,
           VkImageLayout from, VkImageLayout to)
{
   const VkImageMemoryBarrier b = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
      .oldLayout = from, .newLayout = to,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
   };
   t->CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
}

const char *
panvk_g2_fx_record(struct g2_frayxel *fx, VkDevice device, VkCommandBuffer cmd, unsigned i,
                   VkFence fence, VkExtent2D size, VkFormat format, VkImage a, VkImage b, VkImage spare)
{
   VK_FROM_HANDLE(vk_device, dev, device);
   const struct vk_device_dispatch_table *t = &dev->dispatch_table;
   const struct vk_physical_device_dispatch_table *p = &dev->physical->dispatch_table;
   VkPhysicalDevice gpu = vk_physical_device_to_handle(dev->physical);
   panvk_fx_dispatch(t, p);
   if (!fx->output[i] && !make_output(fx, device, i, size))
      return "OUTPUT";
   VkImage out = fx->output[i];
   if (!fx->context) {
      VkFormatProperties src, dst;
      p->GetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R8G8B8A8_UNORM, &src);
      p->GetPhysicalDeviceFormatProperties(gpu, format, &dst);
      if (!(src.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
          !(dst.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT))
         return "FORMAT";
      fx->context = fxCreateBudgetedVulkan(gpu, device, size.width, size.height, format, a, b,
                                           2, &out, 1, NULL, 384ull << 20);
      if (!fx->context) {
         mesa_logw("panvk framegen: Frayxel init: %s", fxErrorVulkan());
         return "INIT";
      }
      const VkQueryPoolCreateInfo query = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * FXVK_SLOT_COUNT,
      };
      if (dev->physical->properties.timestampComputeAndGraphics &&
          t->CreateQueryPool(device, &query, NULL, &fx->queries) != VK_SUCCESS)
         fx->queries = VK_NULL_HANDLE;
      mesa_logi("panvk framegen: FRAYXEL 2x, scratch %llu bytes per slot",
                (unsigned long long)fxScratchBytesVulkan(fx->context));
   } else if (fxBindVulkan(fx->context, i, size.width, size.height, format, a, b, &out, 1, fence)) {
      mesa_logw("panvk framegen: Frayxel bind: %s", fxErrorVulkan());
      return "BIND";
   }
   if (fx->queries) {
      t->CmdResetQueryPool(cmd, fx->queries, 2 * i, 2);
      t->CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, fx->queries, 2 * i);
   }
   transition(t, cmd, a, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   transition(t, cmd, b, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   transition(t, cmd, out, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
   if (fxRecordSlotVulkan(fx->context, i, cmd))
      return "RECORD";
   transition(t, cmd, a, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
   transition(t, cmd, b, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
   transition(t, cmd, out, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   transition(t, cmd, spare, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   const VkImageBlit region = {
      .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
      .srcOffsets[1] = {size.width, size.height, 1},
      .dstOffsets[1] = {size.width, size.height, 1},
   };
   t->CmdBlitImage(cmd, out, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, spare,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_NEAREST);
   transition(t, cmd, spare, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
   if (fx->queries)
      t->CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, fx->queries, 2 * i + 1);
   return NULL;
}

void
panvk_g2_fx_stats(struct g2_frayxel *fx, VkDevice device, unsigned i, struct g2_interp_stats *stats)
{
   VK_FROM_HANDLE(vk_device, dev, device);
   uint64_t time[2];
   *stats = (struct g2_interp_stats){0};
   if (fx->queries && dev->dispatch_table.GetQueryPoolResults(
          device, fx->queries, 2 * i, 2, sizeof(time), time, sizeof(time[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
      stats->gpu_ms = (time[1] - time[0]) * dev->physical->properties.timestampPeriod / 1e6;
}
