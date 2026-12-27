/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_DESCRIPTOR_SET_H
#define PANVK_DESCRIPTOR_SET_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdint.h>

#include "util/bitset.h"
#include "util/vma.h"

#include "panvk_macros.h"

#include "vk_descriptor_update_template.h"
#include "vk_object.h"

#include "panvk_descriptor_set_layout.h"

struct pan_kmod_bo;
struct panvk_priv_bo;
struct panvk_sysvals;
struct panvk_descriptor_pool;
struct panvk_descriptor_set_layout;

struct panvk_opaque_desc {
   uint32_t data[PANVK_DESCRIPTOR_SIZE / sizeof(uint32_t)];
};

#if PAN_ARCH < 9
struct panvk_ssbo_addr {
   uint64_t base_addr;
   uint32_t size;
   uint32_t zero[5]; /* Must be zero! */
};
#endif

struct panvk_descriptor_set {
   struct vk_object_base base;
   struct panvk_descriptor_pool *pool;
   const struct panvk_descriptor_set_layout *layout;
   struct {
      uint64_t dev;
      void *host;

      /* Dirty range, or SIZE_MAX, 0 for clean */
      size_t dirty_min, dirty_max;
   } descs;

   /* Includes adjustment for variable-sized descriptors */
   unsigned desc_count;

   /* The set holds a reference to its layout itself, its pool does not. */
   bool layout_ref;

   /* Last, and only touched for layouts that have dynamic buffers: this is most of the set, and a
    * game allocates thousands of sets per frame. */
   struct {
      uint64_t dev_addr;
      uint64_t size;
   } dyn_bufs[MAX_DYNAMIC_BUFFERS];
};

/* What allocating a set needs to know of its layout. The pool keeps a reference for as long as it
 * lives, so that allocating sets does not go to the layouts at all: a game that allocates
 * thousands of sets per frame from hundreds of layouts pays a cache miss and an atomic each time
 * otherwise. */
struct panvk_desc_pool_layout {
   struct panvk_descriptor_set_layout *layout;
   const struct panvk_descriptor_set_binding_layout *bindings;
   uint32_t desc_count;
   uint16_t dyn_buf_count;
   bool plain;
};

/* Some applications allocate from several hundred layouts: with too few slots and one place per
 * layout, freeing their sets keeps hitting the reference count's atomic. */
#define PANVK_DESC_POOL_LAYOUTS 1024 /* a power of two */
#define PANVK_DESC_POOL_PROBES  8

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_descriptor_set, base, VkDescriptorSet,
                               VK_OBJECT_TYPE_DESCRIPTOR_SET)

struct panvk_descriptor_pool {
   struct vk_object_base base;

   /* What allocating a set from a linear pool reads, together: an application with a pool per
    * layout finds none of it in the cache. */

   /* The slot of layouts[] used last. A copy, the reference is the slot's. */
   struct panvk_desc_pool_layout last_layout;
   struct panvk_descriptor_set *sets;
   uint32_t max_sets;

   /* The pool was created without VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT: its sets only
    * go all at once. Those before next_set are in use, and so are all but the first free_descs
    * descriptors of mem. desc_heap, free_sets and first_free_word are for the other pools. */
   bool linear;
   uint32_t next_set;
   uint32_t free_descs;

   struct {
      uint64_t dev;
      void *host;
      /* desc_bo's. NULL if the pool was created with
       * VK_DESCRIPTOR_POOL_CREATE_HOST_ONLY_BIT_EXT, and dev is 0 then. */
      struct pan_kmod_bo *bo;
   } mem;

   /* Linear pools: no set from this one on was in use before the last reset. */
   uint32_t used_sets;

   /* Linear pools: where the device's panvk_desc_order has the last allocation from this one. */
   uint32_t order;

   /* Some set has a name or a reference to its layout, to be given back before it is used again.
    * Asking the sets themselves would fetch each of them. */
   bool sets_hold;

   struct panvk_priv_bo *desc_bo;
   struct util_vma_heap desc_heap;
   uint64_t desc_heap_size;

   /* Initialize to ones */
   BITSET_WORD *free_sets;
   /* No set is free in the words before this one. */
   uint32_t first_free_word;

   /* Indexed by a hash of the layout's address. */
   struct panvk_desc_pool_layout layouts[PANVK_DESC_POOL_LAYOUTS];
};

/* The linear pools that sets came from, in turn. An application with hundreds of them goes through
 * them in nearly the same order every frame, and each is out of the cache by then: what followed
 * the last time is prefetched. The addresses are never followed, the pools may be gone. */
#define PANVK_DESC_ORDER_SIZE 4096 /* a power of two */
struct panvk_desc_order {
   /* The next entry to write, and the older one that the last allocation repeats. */
   uint32_t at, follow;
   struct {
      uintptr_t pool, bindings;
   } e[PANVK_DESC_ORDER_SIZE];
   /* The thread whose allocations are in here, 0 for none yet. Every thread reads it for every
    * set: it is not next to at, which that thread writes. */
   uintptr_t thread;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(panvk_descriptor_pool, base, VkDescriptorPool,
                               VK_OBJECT_TYPE_DESCRIPTOR_POOL)

VkResult panvk_per_arch(descriptor_set_write)(struct panvk_descriptor_set *set,
                                              const VkWriteDescriptorSet *write,
                                              bool write_immutable_samplers);

void panvk_per_arch(descriptor_set_write_template)(
   struct panvk_descriptor_set *set,
   const struct vk_descriptor_update_template *template, const void *data,
   bool write_immutable_samplers);

void panvk_per_arch(descriptor_set_flush)(struct panvk_descriptor_set *set);

#endif /* PANVK_VX_DESCRIPTOR_SET_H */
