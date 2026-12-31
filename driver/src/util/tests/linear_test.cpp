/*
 * Copyright © 2023 Intel Corporation.
 * SPDX-License-Identifier: MIT
 */

#include <gtest/gtest.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include "util/ralloc.h"

TEST(LinearAlloc, Basic)
{
   void *ctx = ralloc_context(NULL);
   linear_ctx *lin_ctx = linear_context(ctx);

   for (unsigned i = 0; i < 1024; i++) {
      linear_alloc_child(lin_ctx, i * 4);
   }

   ralloc_free(ctx);
}

TEST(LinearAlloc, RallocParent)
{
   void *ctx = ralloc_context(NULL);
   linear_ctx *lin_ctx = linear_context(ctx);
   EXPECT_EQ(ralloc_parent_of_linear_context(lin_ctx), ctx);
   ralloc_free(ctx);
}

TEST(LinearAlloc, StrCat)
{
   void *ctx = ralloc_context(NULL);
   linear_ctx *lin_ctx = linear_context(ctx);

   char *s = linear_strdup(lin_ctx, "hello,");
   bool ok = linear_strcat(lin_ctx, &s, " triangle");
   EXPECT_TRUE(ok);
   EXPECT_STREQ(s, "hello, triangle");

   ralloc_free(ctx);
}

TEST(LinearAlloc, RewriteTail)
{
   void *ctx = ralloc_context(NULL);
   linear_ctx *lin_ctx = linear_context(ctx);

   char *s = linear_strdup(lin_ctx, "hello, world");
   size_t start = 7;
   bool ok = linear_asprintf_rewrite_tail(lin_ctx, &s, &start, "%s", "triangle");
   EXPECT_TRUE(ok);
   EXPECT_STREQ(s, "hello, triangle");
   EXPECT_EQ(start, 7 + 8);

   ralloc_free(ctx);
}

TEST(LinearAlloc, AvoidWasteAfterLargeAlloc)
{
   void *ctx = ralloc_context(NULL);
   linear_ctx *lin_ctx = linear_context(ctx);

   char *first = (char *) linear_alloc_child(lin_ctx, 32);

   /* Large allocation that would force a larger buffer. */
   linear_alloc_child(lin_ctx, 1024 * 16);

   char *second = (char *) linear_alloc_child(lin_ctx, 32);

   EXPECT_EQ(second - first, 32);

   ralloc_free(ctx);
}

TEST(LinearAlloc, Options)
{
   void *ctx = ralloc_context(NULL);

   linear_opts opts = {};
   opts.min_buffer_size = 8192;

   linear_ctx *lin_ctx = linear_context_with_opts(ctx, &opts);

   /* Assert allocations spanning the first 8192 bytes are contiguous. */
   char *first = (char *)linear_alloc_child(lin_ctx, 1024);
   for (int i = 1; i < 8; i++) {
      char *ptr = (char *)linear_alloc_child(lin_ctx, 1024);
      EXPECT_EQ(ptr - first, 1024 * i);
   }

   ralloc_free(ctx);
}

TEST(LinearAlloc, ResetRetainsFirstBuffer)
{
   for (unsigned min_size : {2048u, 8192u}) {
      void *parent = ralloc_context(NULL);
      linear_opts opts = {};
      opts.min_buffer_size = min_size;
      linear_ctx *ctx = linear_context_with_opts(parent, &opts);
      ASSERT_NE(ctx, nullptr);
      void *first = linear_alloc_child(ctx, 1);
#ifndef NDEBUG
      size_t initial_size = ralloc_total_size(ctx);
#endif
      for (unsigned round = 0; round < 8; round++) {
         for (unsigned i = 0; i < 20; i++) {
            void *p = linear_alloc_child(ctx, 1024);
            ASSERT_NE(p, nullptr);
            EXPECT_EQ((uintptr_t)p % 8, 0u);
            memset(p, 0xff, 1024);
         }
         ASSERT_NE(linear_alloc_child(ctx, 1024 * 1024), nullptr);
         linear_reset_context(ctx);
#ifndef NDEBUG
         EXPECT_EQ(ralloc_total_size(ctx), initial_size);
#endif
         EXPECT_EQ(ralloc_parent_of_linear_context(ctx), parent);
         EXPECT_EQ(linear_zalloc_child(ctx, 8), first);
         EXPECT_EQ(*(uint64_t *)first, 0u);
         linear_reset_context(ctx);
         linear_reset_context(ctx);
      }
      linear_free_context(ctx);
      ralloc_free(parent);
   }
   linear_reset_context(NULL);
}

TEST(LinearAlloc, ResetReleasesChildren)
{
   void *parent = ralloc_context(NULL);
   linear_ctx *ctx = linear_context(parent);
   linear_ctx *child = linear_context(ctx);
   unsigned destroyed = 0;
   unsigned **observer = ralloc(child, unsigned *);
   *observer = &destroyed;
   ralloc_set_destructor(observer, [](void *p) { ++**(unsigned **)p; });
   ASSERT_NE(linear_alloc_child(child, 1024 * 1024), nullptr);
   linear_reset_context(ctx);
   EXPECT_EQ(destroyed, 1u);
   linear_reset_context(ctx);
   EXPECT_EQ(destroyed, 1u);
   EXPECT_EQ(ralloc_parent_of_linear_context(ctx), parent);
   ralloc_free(parent);
}
