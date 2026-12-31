/*
 * Copyright 2026 mali-g2-project
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_BIG_STACK_H
#define PANVK_BIG_STACK_H

#include <stdbool.h>
#include <stdint.h>

#include "util/macros.h"

struct vk_instance_dispatch_table;
struct vk_physical_device_dispatch_table;
struct vk_device_dispatch_table;

/* Applications call Vulkan on threads with 64 KiB of stack, or on stacks of their own (coroutines, guest threads), and compiling
 * a pipeline takes over 90 KiB. With less than PANVK_STACK_ENOUGH left, a function runs on a stack of the driver's. It stays on
 * the application's thread: allocation callbacks must be called there, and locks and thread-local variables keep working.
 *
 * PANVK_G2_BIG_STACK (debug.mesa.panvk.g2.big.stack): 0 never, 1 when too little is left (default), 2 always. */
#define PANVK_STACK_ENOUGH (512 * 1024)

/* Where sp has PANVK_STACK_ENOUGH bytes below it on this thread's own stack: size bytes from low on. */
struct panvk_stack_bounds {
   uintptr_t low, size;
   bool known;
};
extern __thread struct panvk_stack_bounds panvk_stack_bounds;

static ALWAYS_INLINE bool
panvk_stack_enough(void)
{
   const struct panvk_stack_bounds *b = &panvk_stack_bounds;
   return likely((uintptr_t)__builtin_frame_address(0) - b->low < b->size);
}

/* Reads the option, once the application's configuration is loaded. */
void panvk_big_stack_init(void);

/* Calls fn(data): right here when there is enough, or none can be had, else on a stack of the driver's. */
void panvk_big_stack_run(void (*fn)(void *data), void *data);

/* Put the wrappers of panvk_big_stack_gen.py into a table. The functions that were in it go to next. */
void panvk_big_stack_wrap_instance(struct vk_instance_dispatch_table *table, struct vk_instance_dispatch_table *next);
void panvk_big_stack_wrap_physical_device(struct vk_physical_device_dispatch_table *table,
                                          struct vk_physical_device_dispatch_table *next);
void panvk_big_stack_wrap_device(struct vk_device_dispatch_table *table, struct vk_device_dispatch_table *next);

bool panvk_big_stack_wanted(void);

#endif
