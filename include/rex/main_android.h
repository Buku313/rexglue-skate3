/**
 * @file        rex/main_android.h
 * @brief       Android process-level helpers (API level query, init/shutdown).
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @note        Android-only glue for the rex runtime. Derived from the Xenia
 *              base/main_android approach: subsystems that dlopen API-gated
 *              libc/libandroid symbols query the device API level through here.
 */

#pragma once

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

namespace rex {

/// Cached device API level (e.g. 33 for Android 13). Resolved on first use via
/// bionic's android_get_device_api_level(); falls back to ro.build.version.sdk.
int GetAndroidApiLevel();

}  // namespace rex

#endif  // REX_PLATFORM_ANDROID
