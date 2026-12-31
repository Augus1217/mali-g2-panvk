/*
 * Copyright 2026 mali-g2-project
 * SPDX-License-Identifier: MIT
 */

#include "panvk_big_stack.h"

#include <pthread.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "util/log.h"
#include "util/u_atomic.h"
#include "util/u_debug.h"

#if defined(__aarch64__) && !defined(__SANITIZE_ADDRESS__)
#if !__has_feature(address_sanitizer)
#define CAN_SWITCH 1
#endif
#endif

#define STACK_BYTES (8u << 20) /* only what is touched takes memory */
#define GUARD_BYTES (64u << 10)
#define MAX_KEPT    16
#define KEEP_PAGES  4 /* the others give their pages back after each use */

enum { NEVER, AUTO, ALWAYS };
static int mode = AUTO;

__thread struct panvk_stack_bounds panvk_stack_bounds;

/* No locks: the child of a fork() must not find one held. */
static struct kept_stack {
   uint32_t busy;
   uintptr_t low;
} kept[MAX_KEPT];

bool
panvk_big_stack_wanted(void)
{
#ifdef CAN_SWITCH
   return mode != NEVER;
#else
   return false;
#endif
}

void
panvk_big_stack_init(void)
{
   mode = CLAMP(debug_get_num_option("PANVK_G2_BIG_STACK", AUTO), NEVER, ALWAYS);
   if (mode == ALWAYS)
      panvk_stack_bounds = (struct panvk_stack_bounds){.known = true};
}

#ifdef CAN_SWITCH
void panvk_stack_switch(void (*fn)(void *), void *data, uintptr_t top);

/* The caller's frame is found through x29, so unwinding goes on through the switch. */
__asm__(".text\n"
        ".p2align 2\n"
        ".globl panvk_stack_switch\n"
        ".hidden panvk_stack_switch\n"
        ".type panvk_stack_switch, %function\n"
        "panvk_stack_switch:\n"
        "   .cfi_startproc\n"
        "   stp x29, x30, [sp, #-16]!\n"
        "   .cfi_def_cfa_offset 16\n"
        "   .cfi_offset x29, -16\n"
        "   .cfi_offset x30, -8\n"
        "   mov x29, sp\n"
        "   .cfi_def_cfa x29, 16\n"
        "   mov x3, x0\n"
        "   mov x0, x1\n"
        "   mov sp, x2\n"
        "   blr x3\n"
        "   mov sp, x29\n"
        "   .cfi_def_cfa sp, 16\n"
        "   ldp x29, x30, [sp], #16\n"
        "   .cfi_def_cfa_offset 0\n"
        "   .cfi_restore x29\n"
        "   .cfi_restore x30\n"
        "   ret\n"
        "   .cfi_endproc\n"
        "   .size panvk_stack_switch, .-panvk_stack_switch\n");

/* On the application's stack, so that threads with enough never leave it. */
static void
find_bounds(void)
{
   struct panvk_stack_bounds *b = &panvk_stack_bounds;
   uintptr_t low = 0, size = 0;

   if (mode == ALWAYS) {
   } else if (syscall(SYS_gettid) == getpid()) {
      /* pthread_getattr_np() reads files for the main thread, on several KiB of stack. The kernel put these 16 bytes at its top. */
      struct rlimit limit;
      const uintptr_t top = getauxval(AT_RANDOM);
      if (top && !getrlimit(RLIMIT_STACK, &limit)) {
         size = MIN2(limit.rlim_cur, (rlim_t)8 << 20);
         low = top - size;
      }
   } else {
      pthread_attr_t attr;
      void *address;
      size_t bytes;
      if (!pthread_getattr_np(pthread_self(), &attr)) {
         if (!pthread_attr_getstack(&attr, &address, &bytes)) {
            low = (uintptr_t)address;
            size = bytes;
         }
         pthread_attr_destroy(&attr);
      }
   }

   b->low = low + PANVK_STACK_ENOUGH;
   b->size = size > PANVK_STACK_ENOUGH ? size - PANVK_STACK_ENOUGH : 0;
   b->known = true;
}

static uintptr_t
map_stack(void)
{
   char *p = mmap(NULL, GUARD_BYTES + STACK_BYTES, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
   if (p == MAP_FAILED)
      return 0;
   if (mprotect(p, GUARD_BYTES, PROT_NONE)) {
      munmap(p, GUARD_BYTES + STACK_BYTES);
      return 0;
   }
   madvise(p + GUARD_BYTES, STACK_BYTES, MADV_NOHUGEPAGE);
#ifdef PR_SET_VMA
   prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME, p + GUARD_BYTES, STACK_BYTES, "panvk stack");
#endif
   return (uintptr_t)p + GUARD_BYTES;
}

static void
unmap_stack(uintptr_t low)
{
   munmap((void *)(low - GUARD_BYTES), GUARD_BYTES + STACK_BYTES);
}

static bool
on_kept_stack(void)
{
   const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
   for (unsigned i = 0; i < MAX_KEPT; i++) {
      const uintptr_t low = p_atomic_read(&kept[i].low);
      if (low && sp - low < STACK_BYTES)
         return sp - low >= PANVK_STACK_ENOUGH;
   }
   return false;
}

__attribute__((destructor)) static void
unmap_kept(void)
{
   for (unsigned i = 0; i < MAX_KEPT; i++) {
      if (p_atomic_cmpxchg(&kept[i].busy, 0, 1) == 0) {
         const uintptr_t low = kept[i].low;
         p_atomic_set(&kept[i].low, 0);
         if (low)
            unmap_stack(low);
         p_atomic_set(&kept[i].busy, 0);
      }
   }
}
#endif

void
panvk_big_stack_run(void (*fn)(void *data), void *data)
{
#ifdef CAN_SWITCH
   if (mode != NEVER && !panvk_stack_bounds.known)
      find_bounds();
   if (mode == NEVER || panvk_stack_enough() || on_kept_stack()) {
      fn(data);
      return;
   }

   uintptr_t low = 0;
   unsigned i;
   for (i = 0; i < MAX_KEPT; i++) {
      if (!p_atomic_read(&kept[i].busy) && p_atomic_cmpxchg(&kept[i].busy, 0, 1) == 0) {
         low = kept[i].low;
         break;
      }
   }
   if (!low) {
      low = map_stack();
      if (i < MAX_KEPT)
         p_atomic_set(&kept[i].low, low);
   }

   if (low) {
      panvk_stack_switch(fn, data, low + STACK_BYTES);
   } else {
      mesa_logw_once("panvk: no memory for a stack, calling on the application's");
      fn(data);
   }

   if (i == MAX_KEPT) {
      if (low)
         unmap_stack(low);
      return;
   }
   if (low && i >= KEEP_PAGES)
      madvise((void *)low, STACK_BYTES, MADV_DONTNEED);
   p_atomic_set(&kept[i].busy, 0);
#else
   fn(data);
#endif
}
