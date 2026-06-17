/**
 * @file        rex/core/filesystem_android.cpp
 * @brief       Android filesystem glue (content:// URIs, fd opening).
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <rex/filesystem.h>

#include <fcntl.h>
#include <unistd.h>

#include <cstring>
#include <string>

namespace rex {
namespace filesystem {

void AndroidInitialize() {
  // JNI/AssetManager wiring is registered from the APK's native entry point.
  // Nothing to do for plain filesystem access.
}

void AndroidShutdown() {}

bool IsAndroidContentUri(const std::string_view source) {
  return source.rfind("content://", 0) == 0;
}

int OpenAndroidContentFileDescriptor(const std::string_view uri, const char* mode) {
  // content:// resolution requires the JVM (ContentResolver.openFileDescriptor)
  // and is wired up in the APK phase. Plain filesystem paths (e.g. the dump at
  // /sdcard/skate3/...) are opened directly here.
  if (IsAndroidContentUri(uri)) {
    return -1;  // TODO(android): resolve via JNI ContentResolver.
  }

  int flags = O_RDONLY;
  if (mode && (std::strchr(mode, 'w') != nullptr || std::strchr(mode, '+') != nullptr)) {
    flags = O_RDWR;
  }
  std::string path(uri);
  return ::open(path.c_str(), flags);
}

}  // namespace filesystem
}  // namespace rex

#endif  // REX_PLATFORM_ANDROID
