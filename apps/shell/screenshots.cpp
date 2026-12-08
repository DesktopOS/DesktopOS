/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saving screenshots
 *   Desktop Shell
 **********************************************************/
#include "screenshots.h"
#include "include/core/SkData.h"
#include "include/core/SkPixmap.h"
#include "include/encode/SkPngEncoder.h"
#include <base/log.h>
#include <base/system/system.h>
#include <base/vmar.h>
#include <cerrno>
#include <cstdio>
#include <drawing/raster.h>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <system_error>
#include <unistd.h>

namespace desktop::shell::screenshots {
namespace {

// The folder the setting's default names, and how many names are tried for one second's pictures.
constexpr const char *kDefault = "Screenshots";
constexpr const char *kHome = "/Home";
constexpr int kAttempts = 100;

// The picture as a PNG, or null. Its alpha is left out when every pixel is opaque.
sk_sp<SkData> encode(const Picture &picture) {
  auto info = SkImageInfo::Make(static_cast<int>(picture.width), static_cast<int>(picture.height),
                                kBGRA_8888_SkColorType, kPremul_SkAlphaType,
                                drawing::spaceOf(picture.primaries));
  auto bytes = info.computeByteSize(picture.stride);
  if (info.isEmpty() || !info.validRowBytes(picture.stride) ||
      SkImageInfo::ByteSizeOverflowed(bytes)) {
    return nullptr;
  }
  try {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, bytes);
    auto *pixels =
        reinterpret_cast<const void *>(mapping.map(picture.pages, bytes, MemoryPermissions::kRead,
                                                   MemoryCache::kWriteBack, 0, mapping.start()));
    SkPixmap pixmap(info, pixels, picture.stride);
    if (pixmap.computeIsOpaque()) {
      pixmap.reset(info.makeAlphaType(kOpaque_SkAlphaType), pixels, picture.stride);
    }
    return SkPngEncoder::Encode(pixmap, {});
  } catch (const std::exception &thrown) {
    base::logError("A screenshot could not be read: %s.", thrown.what());
    return nullptr;
  }
}

// All of `data` to `file`, or why not.
int write(int file, const SkData &data) {
  const auto *from = data.bytes();
  auto left = data.size();
  while (left) {
    auto written = ::write(file, from, left);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return errno;
    }
    from += written;
    left -= static_cast<size_t>(written);
  }
  return 0;
}
} // namespace

std::string folderOf(std::string_view setting, std::string_view home) {
  std::string base(home.empty() ? std::string_view(kHome) : home);
  if (setting.starts_with('/')) {
    return std::string(setting);
  }
  if (setting == "~") {
    return base;
  }
  if (setting.starts_with("~/")) {
    setting.remove_prefix(2);
  }
  return base + "/" + std::string(setting.empty() ? std::string_view(kDefault) : setting);
}

std::string nameOf(const std::tm &when, int attempt) {
  char name[64];
  std::snprintf(name, sizeof(name), "Screenshot %04d-%02d-%02d %02d.%02d.%02d", when.tm_year + 1900,
                when.tm_mon + 1, when.tm_mday, when.tm_hour, when.tm_min, when.tm_sec);
  return std::string(name) + (attempt > 1 ? " " + std::to_string(attempt) : "") + ".png";
}

Saved save(const Picture &picture, const std::string &folder, const std::tm &when) {
  auto data = encode(picture);
  if (!data) {
    return {{}, EIO};
  }

  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) {
    return {{}, error.value()};
  }
  for (int attempt = 1; attempt <= kAttempts; ++attempt) {
    auto path = folder + "/" + nameOf(when, attempt);
    auto file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (file < 0) {
      if (errno == EEXIST) {
        continue;
      }
      return {{}, errno};
    }
    // A picture that is not all there is not left behind.
    auto failed = write(file, *data);
    if (::close(file) != 0 && !failed) {
      failed = errno;
    }
    if (failed) {
      ::unlink(path.c_str());
      return {{}, failed};
    }
    return {path, 0};
  }
  return {{}, EEXIST};
}
} // namespace desktop::shell::screenshots
