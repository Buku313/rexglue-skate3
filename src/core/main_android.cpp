/**
 * @file        rex/core/main_android.cpp
 * @brief       Android process-level helpers implementation.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <rex/main_android.h>

#include <android/api-level.h>

#include <cstdlib>
#include <sys/system_properties.h>

namespace rex {

namespace {

int QueryApiLevel() {
  // Preferred: bionic API, available since API 24. Returns the device API level.
  int level = android_get_device_api_level();
  if (level > 0) {
    return level;
  }
  // Fallback: read the system property directly.
  char value[PROP_VALUE_MAX] = {0};
  if (__system_property_get("ro.build.version.sdk", value) > 0) {
    return std::atoi(value);
  }
  return 0;
}

}  // namespace

int GetAndroidApiLevel() {
  // Device API level is immutable for the process lifetime; cache it.
  static const int kApiLevel = QueryApiLevel();
  return kApiLevel;
}

}  // namespace rex

#endif  // REX_PLATFORM_ANDROID
