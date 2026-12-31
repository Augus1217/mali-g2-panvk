/*
 * Copyright 2026 mali-g2-project
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_G2_FRAMEGEN_H
#define PANVK_G2_FRAMEGEN_H

#include <stdbool.h>
#include <stdint.h>

#include "vulkan/vulkan_core.h"

/* Frame generation at present time, for any application. On Android the swapchain belongs to the
 * system's Vulkan loader and the driver only sees single images, so with the switch on the driver
 * puts its own functions in the loader's table of swapchain entry points (the copy of the loader
 * that opened this driver, found from the caller's address) and works like a layer: it asks for
 * spare swapchain images, and at each vkQueuePresentKHR acquires one, draws a frame into it and
 * presents it ahead of the application's.
 *
 * PANVK_G2_FRAMEGEN (debug.mesa.panvk.g2.framegen), default 3 in TOTKDroid and 0 elsewhere:
 *   0  nothing is touched
 *   1  the entry points are taken and presents counted, nothing else changes
 *   2  the previous frame is shown once more before each new one (pacing test)
 *   3  a frame is made from the motion between the two
 *   4  shows the motion vectors (test)
 *   5  a frame made by Lossless Scaling's shaders from the user's own Lossless.dll (panvk_g2_lsfg.h; a driver
 *      built with -Dpanvk-g2-lsfg=true), else as 3
 *   6  Frayxel 2x (Android, SDR), else as 3
 * The application's panvk.conf can set it too (panvk_app_conf).
 * An application that makes more than one frame in two refreshes by itself is left alone: the
 * screen has no room for generated frames then.
 *
 * PANVK_G2_HUD (0, 1, 2), PANVK_G2_HUD_POS, PANVK_G2_HUD_SIZE: the overlay (panvk_g2_hud.h), on every presented
 * image, generated ones included. Without frame generation it costs a submission per frame, and on Android it needs
 * nothing of the loader: the driver draws it when a presented image is handed over (panvk_g2_overlay_release).
 *
 * The same hook, also without frame generation:
 *   PANVK_G2_FPS_LIMIT (10..240, 0 none): the most frames a second the application presents; its present is held
 *     until it is due.
 *   PANVK_G2_PACE (0 off, 1 automatic, 2 only the log, 20..144 at this rate): the application's own frames are shown
 *     evenly (panvk_g2_pace.h), without generated ones and without holding the application.
 *   PANVK_G2_REFRESH (60..144, default 120): the refresh rate asked for while generating.
 * Elsewhere the swapchain is Mesa's: the driver's own entry points stand before the common ones, and all of this
 * but PANVK_G2_PACE works the same.
 * Every 5 s the frame rates go into <package>.status for a companion app (panvk_app_status).
 */
#ifdef VK_USE_PLATFORM_ANDROID_KHR
void panvk_g2_framegen_hook_loader(const void *caller);
/* The device may come from another copy of the loader than the instance: S2Arm makes the instance with a private copy that
 * opens this driver, and calls everything else through the system's. Called within vkCreateDevice. */
void panvk_g2_framegen_device_created(VkDevice device);
/* Called while the device still works. */
void panvk_g2_framegen_device_destroyed(VkDevice device);
/* Images made for a swapchain have to allow copies into them. */
bool panvk_g2_overlay_on(void);
/* Within vkQueueSignalReleaseImageANDROID, which every loader calls for each image presented: draws the overlay on it
 * unless frame generation did. *drawn then takes the place of the semaphores to wait for. */
VkResult panvk_g2_overlay_release(VkQueue queue, VkImage image, uint32_t *wait_count, const VkSemaphore **waits,
                                  VkSemaphore *drawn);
#else
VkResult panvk_g2_framegen_present(VkQueue queue, const VkPresentInfoKHR *info);
#endif

/* Submissions that waited on the CPU for a fence of somebody else's, the screen's mostly, and for how long. */
extern uint64_t panvk_g2_foreign_waits, panvk_g2_foreign_wait_ns;

#endif
