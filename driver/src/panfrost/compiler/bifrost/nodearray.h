/*
 * Copyright (C) 2021 Icecream95
 * SPDX-License-Identifier: MIT
 */

/* A nodearray is an array type that is either sparse or dense, depending on
 * the number of elements.
 *
 * When the number of elements is over a threshold (max_sparse), the dense mode
 * is used, and the nodearray is simply a container for an array.
 *
 * In sparse mode, the array has elements with a node index and a value, in no
 * particular order. A node may appear more than once, and then its value is all
 * of them ORed together. Nonexistent elements are treated as zero.
 *
 * Adding an element is therefore an append, which matters as the interference
 * graph of a large shader has a million of them.
 *
 * Function names follow ARM instruction names: orr does *elem |= value.
 */

#ifndef __BIFROST_NODEARRAY_H
#define __BIFROST_NODEARRAY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A value that may be stored in a nodearray element, used directly for dense
 * elements and included into sparse elements.
 */
typedef uint16_t nodearray_value;

#define NODEARRAY_MAX_VALUE 0xffff

/* Type storing sparse nodearray elements, consisting of a nodearray_value at
 * the bottom and a nodearray_key at the top.
 */
typedef uint64_t nodearray_sparse;

typedef struct {
   union {
      nodearray_sparse *sparse;
      nodearray_value *dense;
   };
   unsigned size;
   unsigned sparse_capacity;
} nodearray;

/* Where dense arrays come from. All of them have the same length, and a big
 * shader has thousands of tens of kilobytes each: one by one, malloc would map
 * every one of them separately, and a process only gets so many mappings. */
#define NODEARRAY_POOL_CHUNK (4u << 20)

typedef struct {
   void **chunks;
   unsigned chunk_count, chunk_capacity;

   /* What is left of the last chunk */
   uint8_t *next;
   size_t left;

   /* Dense arrays given back, linked through their first bytes */
   void *unused;
} nodearray_pool;

/* Align sizes to 16-bytes for SIMD purposes */
#define NODEARRAY_DENSE_ALIGN(x) ALIGN_POT(x, 16)

#define nodearray_sparse_foreach(buf, elem)                                    \
   for (nodearray_sparse *elem = (buf)->sparse;                                \
        elem < (buf)->sparse + (buf)->size; elem++)

#define nodearray_dense_foreach(buf, elem)                                     \
   for (nodearray_value *elem = (buf)->dense;                                  \
        elem < (buf)->dense + (buf)->size; elem++)

#define nodearray_dense_foreach_64(buf, elem)                                  \
   for (uint64_t *elem = (uint64_t *)(buf)->dense;                             \
        (nodearray_value *)elem < (buf)->dense + (buf)->size; elem++)

static inline bool
nodearray_is_sparse(const nodearray *a)
{
   return a->sparse_capacity != ~0U;
}

static inline void
nodearray_init(nodearray *a)
{
   memset(a, 0, sizeof(nodearray));
}

static inline nodearray_value *
nodearray_pool_alloc(nodearray_pool *pool, unsigned max)
{
   const size_t size = NODEARRAY_DENSE_ALIGN((size_t)max) * sizeof(nodearray_value);

   if (pool->unused) {
      void *dense = pool->unused;
      memcpy(&pool->unused, dense, sizeof(void *));
      memset(dense, 0, size);
      return (nodearray_value *)dense;
   }

   if (pool->left < size) {
      const size_t chunk = MAX2(size, MIN2(size * 64, NODEARRAY_POOL_CHUNK));

      if (pool->chunk_count == pool->chunk_capacity) {
         pool->chunk_capacity = MAX2(pool->chunk_capacity * 2, 16);
         pool->chunks = (void **)realloc(pool->chunks,
                                         pool->chunk_capacity * sizeof(void *));
      }

      pool->next = (uint8_t *)calloc(1, chunk);
      pool->left = chunk;
      pool->chunks[pool->chunk_count++] = pool->next;
   }

   nodearray_value *dense = (nodearray_value *)pool->next;
   pool->next += size;
   pool->left -= size;
   return dense;
}

/* Dense arrays from the pool are gone after this */
static inline void
nodearray_pool_fini(nodearray_pool *pool)
{
   for (unsigned i = 0; i < pool->chunk_count; ++i)
      free(pool->chunks[i]);

   free(pool->chunks);
   memset(pool, 0, sizeof(*pool));
}

static inline void
nodearray_reset(nodearray_pool *pool, nodearray *a)
{
   if (nodearray_is_sparse(a)) {
      free(a->sparse);
   } else {
      memcpy(a->dense, &pool->unused, sizeof(void *));
      pool->unused = a->dense;
   }

   nodearray_init(a);
}

static inline nodearray_sparse
nodearray_encode(unsigned key, nodearray_value value)
{
   static_assert(sizeof(nodearray_value) == sizeof(uint16_t), "sizes mismatch");
   return ((nodearray_sparse)key << 16) | value;
}

static inline unsigned
nodearray_sparse_key(const nodearray_sparse *elem)
{
   static_assert(sizeof(nodearray_value) == sizeof(uint16_t), "sizes mismatch");
   return *elem >> 16;
}

static inline nodearray_value
nodearray_sparse_value(const nodearray_sparse *elem)
{
   return *elem & NODEARRAY_MAX_VALUE;
}

static inline void
nodearray_orr(nodearray_pool *pool, nodearray *a, unsigned key,
              nodearray_value value, unsigned max_sparse, unsigned max)
{
   assert(key < max);

   if (!value)
      return;

   if (nodearray_is_sparse(a)) {
      if (a->size < max_sparse && (a->size + 1) < max / 4) {
         if (a->size == a->sparse_capacity) {
            a->sparse_capacity = MIN2(MAX2(a->sparse_capacity * 2, 32), max / 4);
            a->sparse = (nodearray_sparse *)realloc(
               a->sparse, a->sparse_capacity * sizeof(nodearray_sparse));
         }

         a->sparse[a->size++] = nodearray_encode(key, value);
         return;
      }

      /* There are too many elements, so convert to a dense array */
      nodearray old = *a;

      a->dense = nodearray_pool_alloc(pool, max);
      a->size = max;
      a->sparse_capacity = ~0U;

      nodearray_sparse_foreach(&old, x) {
         assert(nodearray_sparse_key(x) < max);
         a->dense[nodearray_sparse_key(x)] |= nodearray_sparse_value(x);
      }

      free(old.sparse);
   }

   a->dense[key] |= value;
}

/* Zero an element and return what it was */
static inline nodearray_value
nodearray_clear(nodearray *a, unsigned key)
{
   nodearray_value value = 0;

   if (nodearray_is_sparse(a)) {
      for (unsigned i = 0; i < a->size;) {
         if (nodearray_sparse_key(&a->sparse[i]) == key) {
            value |= nodearray_sparse_value(&a->sparse[i]);
            a->sparse[i] = a->sparse[--a->size];
         } else {
            ++i;
         }
      }
   } else {
      value = a->dense[key];
      a->dense[key] = 0;
   }

   return value;
}

#ifdef __cplusplus
} /* extern C */
#endif

#endif
