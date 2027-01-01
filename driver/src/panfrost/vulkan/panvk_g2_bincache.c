/*
 * Copyright (C) 2026 Mali G2 PanVK contributors
 * SPDX-License-Identifier: MIT
 */

/* PANVK_G2_BIN_CACHE (debug.mesa.panvk.g2.bin.cache, MB, 0 is off): what the compiler back end made,
 * by everything that went into it.
 *
 * The pipeline cache looks a shader up by its SPIR-V and the state, and stages that are linked go
 * in together, so one vertex shader used with ten fragment shaders is compiled ten times. Most of
 * the time the linking changes nothing and the back end, which is where most of the time goes, gets
 * the same program again. A thread that wants a program another one is compiling waits for it,
 * unless the other thread has a lower priority: a draw must not wait for a background compile. */

#include "panvk_g2_bincache.h"

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "c11/threads.h"
#include "compiler/pan_compiler.h"
#include "util/hash_table.h"
#include "util/list.h"
#include "util/u_debug.h"
#include "util/u_dynarray.h"

DEBUG_GET_ONCE_NUM_OPTION(g2_bin_cache, "PANVK_G2_BIN_CACHE", 8)

struct bincache_entry {
   struct list_head link; /* most recently used first, once it is ready */
   blake3_hash key;
   bool ready;
   int nice; /* of the thread that compiles it */
   struct pan_shader_info info;
   unsigned size;
   void *data;
};

struct panvk_g2_bincache {
   mtx_t lock;
   cnd_t done;
   struct hash_table *entries;
   struct list_head lru;
   uint64_t size, limit;
};

static uint32_t
key_hash(const void *key)
{
   return *(const uint32_t *)key;
}

static bool
key_equal(const void *a, const void *b)
{
   return !memcmp(a, b, sizeof(blake3_hash));
}

static int
thread_nice(void)
{
#ifndef _WIN32
   return getpriority(PRIO_PROCESS, 0);
#else
   return 0;
#endif
}

static uint64_t
entry_size(const struct bincache_entry *e)
{
   return sizeof(*e) + e->size;
}

static void
remove_entry(struct panvk_g2_bincache *cache, struct bincache_entry *e)
{
   if (e->ready) {
      list_del(&e->link);
      cache->size -= entry_size(e);
   }
   _mesa_hash_table_remove_key(cache->entries, e->key);
   free(e->data);
   free(e);
}

struct panvk_g2_bincache *
panvk_g2_bincache_create(void)
{
   const int64_t mb = debug_get_option_g2_bin_cache();
   if (mb <= 0)
      return NULL;

   struct panvk_g2_bincache *cache = calloc(1, sizeof(*cache));
   if (!cache)
      return NULL;
   cache->entries = _mesa_hash_table_create(NULL, key_hash, key_equal);
   if (!cache->entries) {
      free(cache);
      return NULL;
   }
   cache->limit = (uint64_t)mb << 20;
   list_inithead(&cache->lru);
   mtx_init(&cache->lock, mtx_plain);
   cnd_init(&cache->done);
   return cache;
}

void
panvk_g2_bincache_destroy(struct panvk_g2_bincache *cache)
{
   if (!cache)
      return;
   hash_table_foreach(cache->entries, he) {
      struct bincache_entry *e = he->data;
      free(e->data);
      free(e);
   }
   _mesa_hash_table_destroy(cache->entries, NULL);
   cnd_destroy(&cache->done);
   mtx_destroy(&cache->lock);
   free(cache);
}

bool
panvk_g2_bincache_get(struct panvk_g2_bincache *cache, const blake3_hash key,
                      struct util_dynarray *binary, struct pan_shader_info *info)
{
   if (!cache)
      return false;

   const int nice = thread_nice();
   bool hit = false;

   mtx_lock(&cache->lock);
   while (true) {
      struct hash_entry *he = _mesa_hash_table_search(cache->entries, key);
      struct bincache_entry *e = he ? he->data : NULL;

      if (!e) {
         e = calloc(1, sizeof(*e));
         if (e) {
            memcpy(e->key, key, sizeof(e->key));
            e->nice = nice;
            if (!_mesa_hash_table_insert(cache->entries, e->key, e))
               free(e);
         }
         break;
      }

      if (e->ready) {
         void *dst = e->size ? util_dynarray_grow_bytes(binary, 1, e->size) : NULL;
         if (e->size && !dst)
            break;
         if (e->size)
            memcpy(dst, e->data, e->size);
         *info = e->info;
         list_move_to(&e->link, &cache->lru);
         hit = true;
         break;
      }

      if (e->nice > nice)
         break;
      cnd_wait(&cache->done, &cache->lock);
   }
   mtx_unlock(&cache->lock);
   return hit;
}

void
panvk_g2_bincache_put(struct panvk_g2_bincache *cache, const blake3_hash key,
                      const struct util_dynarray *binary, const struct pan_shader_info *info)
{
   if (!cache)
      return;

   mtx_lock(&cache->lock);
   struct hash_entry *he = _mesa_hash_table_search(cache->entries, key);
   struct bincache_entry *e = he ? he->data : NULL;

   /* Two threads may have compiled it. */
   if (e && !e->ready) {
      e->size = binary->size;
      e->data = e->size ? malloc(e->size) : NULL;
      if (e->size && !e->data) {
         /* Those who wait find nothing and compile it. */
         remove_entry(cache, e);
      } else {
         if (e->size)
            memcpy(e->data, binary->data, e->size);
         e->info = *info;
         e->ready = true;
         list_add(&e->link, &cache->lru);
         cache->size += entry_size(e);
         while (cache->size > cache->limit && !list_is_singular(&cache->lru))
            remove_entry(cache, list_last_entry(&cache->lru, struct bincache_entry, link));
      }
      cnd_broadcast(&cache->done);
   }
   mtx_unlock(&cache->lock);
}
