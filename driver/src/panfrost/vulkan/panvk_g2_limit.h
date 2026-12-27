/*
 * SPDX-License-Identifier: MIT
 *
 * PANVK_G2_FPS_LIMIT: the most frames a second the application may present, 10..240, 0 for no limit. It only ever
 * slows it: an application that runs faster than anyone needs heats the device up, and is slower for it later on.
 */

#ifndef PANVK_G2_LIMIT_H
#define PANVK_G2_LIMIT_H

#include "util/os_time.h"
#include "util/u_atomic.h"
#include "util/u_debug.h"

#include "panvk_g2_trace.h"

DEBUG_GET_ONCE_NUM_OPTION(g2_fps_limit, "PANVK_G2_FPS_LIMIT", 0)

static inline int
panvk_g2_fps_limit(void)
{
   const int64_t limit = panvk_g2_live(PANVK_G2_LIVE_FPS_LIMIT, debug_get_option_g2_fps_limit());
   return limit >= 10 && limit <= 240 ? limit : 0;
}

/* Holds the application's present until it is due, so that presents come evenly spaced however long each frame took
 * (frame generation places its frames from the time of the present). */
static inline void
panvk_g2_limit_present(void)
{
   static int64_t due;
   const int limit = panvk_g2_fps_limit();
   if (!limit)
      return;
   const int64_t interval = 1000000000ll / limit;
   int64_t now = os_time_get_nano();
   int64_t next = p_atomic_read(&due);
   /* Behind by more than a frame: start again from now instead of catching up. */
   if (!next || now - next > interval)
      next = now;
   if (next > now)
      os_time_nanosleep_until(next);
   p_atomic_set(&due, next + interval);
}

#endif
