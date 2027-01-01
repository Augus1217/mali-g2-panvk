/*
 * Copyright (C) 2026 Mali G2 PanVK contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef BI_MAP_H
#define BI_MAP_H

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "util/macros.h"
#include "util/ralloc.h"

/* A sparse map from SSA values to 32-bit numbers, for passes that keep one or two per block and spend
 * their time in it. Open addressing with 8 bytes per entry; copying and clearing are a memcpy and a
 * memset. BI_MAP_NONE is the number of a value that is not there, and setting it removes one. */
#define BI_MAP_NONE UINT32_MAX

struct bi_map {
   uint64_t *entries; /* the value + 1, then the number in the low half; 0 is free */
   uint32_t size;     /* a power of two, or 0 */
   uint32_t used;     /* also counts removed ones */
   void *memctx;
};

static inline void
bi_map_init(struct bi_map *map, void *memctx)
{
   *map = (struct bi_map){.memctx = memctx};
}

static inline void
bi_map_fini(struct bi_map *map)
{
   ralloc_free(map->entries);
   map->entries = NULL;
   map->size = map->used = 0;
}

static inline void
bi_map_clear(struct bi_map *map)
{
   if (map->used)
      memset(map->entries, 0, map->size * sizeof(*map->entries));
   map->used = 0;
}

/* Where the key is, or the free entry where it goes */
static inline uint64_t *
bi_map_slot(const struct bi_map *map, uint32_t key)
{
   const uint32_t mask = map->size - 1;
   uint32_t i = (key * 0x9e3779b1u) >> 7;

   while (true) {
      uint64_t *e = &map->entries[i & mask];
      if (!*e || (uint32_t)(*e >> 32) == key + 1)
         return e;
      i++;
   }
}

static inline uint32_t
bi_map_get(const struct bi_map *map, uint32_t key)
{
   if (!map->used)
      return BI_MAP_NONE;

   const uint64_t e = *bi_map_slot(map, key);
   return e ? (uint32_t)e : BI_MAP_NONE;
}

static inline void
bi_map_set(struct bi_map *map, uint32_t key, uint32_t number)
{
   assert(key != UINT32_MAX);
   if (2 * (map->used + 1) > map->size) {
      if (number == BI_MAP_NONE && bi_map_get(map, key) == BI_MAP_NONE)
         return;

      struct bi_map old = *map;
      map->size = MAX2(16, old.size * 2);
      map->used = 0;
      map->entries = rzalloc_array(map->memctx, uint64_t, map->size);
      for (uint32_t i = 0; i < old.size; i++) {
         if ((uint32_t)old.entries[i] != BI_MAP_NONE && old.entries[i]) {
            *bi_map_slot(map, (uint32_t)(old.entries[i] >> 32) - 1) = old.entries[i];
            map->used++;
         }
      }
      ralloc_free(old.entries);
   }

   uint64_t *e = bi_map_slot(map, key);
   if (!*e) {
      if (number == BI_MAP_NONE)
         return;
      map->used++;
   }
   *e = ((uint64_t)(key + 1) << 32) | number;
}

static inline void
bi_map_copy(struct bi_map *map, const struct bi_map *from)
{
   if (map->size != from->size) {
      ralloc_free(map->entries);
      map->entries = from->size ? ralloc_array(map->memctx, uint64_t, from->size) : NULL;
      map->size = from->size;
   }
   if (from->size)
      memcpy(map->entries, from->entries, from->size * sizeof(*map->entries));
   map->used = from->used;
}

/* The map may be changed for keys that are already in it */
#define bi_map_foreach(map, key, number)                                                            \
   for (uint32_t i_ = 0; i_ < (map)->size; i_++)                                                    \
      for (uint32_t key = (uint32_t)((map)->entries[i_] >> 32) - 1,                                 \
                    UNUSED number = (uint32_t)(map)->entries[i_],                                   \
                    once_ = (map)->entries[i_] && number != BI_MAP_NONE;                            \
           once_; once_ = 0)

#endif
