/*
 * Copyright 2026 mali-g2-project
 * SPDX-License-Identifier: MIT
 */

#pragma once
#include "vk_dispatch_table.h"

static thread_local const vk_device_dispatch_table *device_dispatch;
static thread_local const vk_physical_device_dispatch_table *physical_dispatch;

extern "C" void
panvk_fx_dispatch(const vk_device_dispatch_table *device, const vk_physical_device_dispatch_table *physical)
{
    device_dispatch = device;
    physical_dispatch = physical;
}

#define vkAllocateDescriptorSets device_dispatch->AllocateDescriptorSets
#define vkAllocateMemory device_dispatch->AllocateMemory
#define vkBindBufferMemory device_dispatch->BindBufferMemory
#define vkBindImageMemory device_dispatch->BindImageMemory
#define vkCmdBindDescriptorSets device_dispatch->CmdBindDescriptorSets
#define vkCmdBindPipeline device_dispatch->CmdBindPipeline
#define vkCmdDispatch device_dispatch->CmdDispatch
#define vkCmdPipelineBarrier device_dispatch->CmdPipelineBarrier
#define vkCmdResetQueryPool device_dispatch->CmdResetQueryPool
#define vkCmdWriteTimestamp device_dispatch->CmdWriteTimestamp
#define vkCreateBuffer device_dispatch->CreateBuffer
#define vkCreateComputePipelines device_dispatch->CreateComputePipelines
#define vkCreateDescriptorPool device_dispatch->CreateDescriptorPool
#define vkCreateDescriptorSetLayout device_dispatch->CreateDescriptorSetLayout
#define vkCreateImage device_dispatch->CreateImage
#define vkCreateImageView device_dispatch->CreateImageView
#define vkCreatePipelineLayout device_dispatch->CreatePipelineLayout
#define vkCreateSampler device_dispatch->CreateSampler
#define vkCreateShaderModule device_dispatch->CreateShaderModule
#define vkDestroyBuffer device_dispatch->DestroyBuffer
#define vkDestroyDescriptorPool device_dispatch->DestroyDescriptorPool
#define vkDestroyDescriptorSetLayout device_dispatch->DestroyDescriptorSetLayout
#define vkDestroyImage device_dispatch->DestroyImage
#define vkDestroyImageView device_dispatch->DestroyImageView
#define vkDestroyPipeline device_dispatch->DestroyPipeline
#define vkDestroyPipelineLayout device_dispatch->DestroyPipelineLayout
#define vkDestroySampler device_dispatch->DestroySampler
#define vkDestroyShaderModule device_dispatch->DestroyShaderModule
#define vkFreeMemory device_dispatch->FreeMemory
#define vkGetBufferMemoryRequirements device_dispatch->GetBufferMemoryRequirements
#define vkGetFenceStatus device_dispatch->GetFenceStatus
#define vkGetImageMemoryRequirements device_dispatch->GetImageMemoryRequirements
#define vkGetImageMemoryRequirements2 device_dispatch->GetImageMemoryRequirements2
#define vkGetPhysicalDeviceFeatures physical_dispatch->GetPhysicalDeviceFeatures
#define vkGetPhysicalDeviceFormatProperties physical_dispatch->GetPhysicalDeviceFormatProperties
#define vkGetPhysicalDeviceMemoryProperties physical_dispatch->GetPhysicalDeviceMemoryProperties
#define vkGetPhysicalDeviceProperties physical_dispatch->GetPhysicalDeviceProperties
#define vkMapMemory device_dispatch->MapMemory
#define vkUnmapMemory device_dispatch->UnmapMemory
#define vkUpdateDescriptorSets device_dispatch->UpdateDescriptorSets
