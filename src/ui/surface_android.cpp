/**
 * @file        rex/ui/surface_android.cpp
 * @brief       ANativeWindow-backed Vulkan surface (size query).
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/ui/surface_android.h>

#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>

#include <android/native_window.h>

namespace rex {
namespace ui {

ANativeWindow* AndroidNativeWindowSurface::window() const {
  if (!sdl_window_) {
    return nullptr;
  }
  // Always read the current ANativeWindow from SDL; it can change when the
  // Android surface is destroyed/recreated, and a cached pointer would dangle.
  return static_cast<ANativeWindow*>(SDL_GetPointerProperty(
      SDL_GetWindowProperties(sdl_window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
}

bool AndroidNativeWindowSurface::GetSizeImpl(uint32_t& width_out, uint32_t& height_out) const {
  // Query size through SDL (which tracks the window lifecycle) rather than the
  // raw ANativeWindow, which may have been destroyed underneath us.
  int width = 0;
  int height = 0;
  if (!sdl_window_ || !SDL_GetWindowSizeInPixels(sdl_window_, &width, &height) || width <= 0 ||
      height <= 0) {
    width_out = 0;
    height_out = 0;
    return false;
  }
  width_out = uint32_t(width);
  height_out = uint32_t(height);
  return true;
}

}  // namespace ui
}  // namespace rex
