/**
 * @file        rex/ui/surface_android.h
 * @brief       Vulkan presentation surface backed by an Android ANativeWindow.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @note        Android uses VK_KHR_android_surface directly against the
 *              ANativeWindow obtained from the SDL3 window, rather than a
 *              windowing-system view wrapper (cf. SDLMetalViewSurface on macOS).
 */

#pragma once

#include <rex/ui/surface.h>

struct ANativeWindow;
struct SDL_Window;

namespace rex {
namespace ui {

// Holds the owning SDL_Window rather than a raw ANativeWindow pointer: SDL can
// destroy/recreate the underlying ANativeWindow across surface changes, so the
// native window is fetched fresh on each use to avoid a use-after-destroy
// (calling ANativeWindow_getWidth on a destroyed window crashes in libgui).
class AndroidNativeWindowSurface final : public Surface {
 public:
  explicit AndroidNativeWindowSurface(SDL_Window* sdl_window) : sdl_window_(sdl_window) {}

  TypeIndex GetType() const override { return kTypeIndex_AndroidNativeWindow; }
  // Current ANativeWindow for this SDL window, or nullptr if unavailable.
  ANativeWindow* window() const;

 protected:
  bool GetSizeImpl(uint32_t& width_out, uint32_t& height_out) const override;

 private:
  SDL_Window* sdl_window_;
};

}  // namespace ui
}  // namespace rex
