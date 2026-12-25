/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gdk/gdk.h>
#include <spice-client.h>

gboolean pirwa_frame_valid (const SpiceDisplayPrimary *primary);
/* The monitor may occupy only part of an aligned QXL primary surface. */
cairo_rectangle_int_t pirwa_frame_monitor_area (const SpiceDisplayPrimary *primary,
                                                const SpiceDisplayMonitorConfig *monitor);
GdkTexture *pirwa_frame_texture_rect (const SpiceDisplayPrimary *primary,
                                      const cairo_rectangle_int_t *rect);
GdkTexture *pirwa_frame_texture (const SpiceDisplayPrimary *primary, GdkTexture *previous,
                                 cairo_region_t *damage);
gboolean pirwa_frame_position (int width, int height, int guest_width, int guest_height, double x,
                               double y, int *guest_x, int *guest_y);
guint pirwa_frame_scancode (guint hardware_keycode);
guint pirwa_frame_key_locks (gboolean caps_lock, gboolean num_lock, gboolean scroll_lock);
