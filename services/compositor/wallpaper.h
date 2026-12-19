/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The picture on the desktop
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "frame.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <ui/appearance.h>

namespace desktop::compositor {

// The system.appearance wallpaper, composed for one output: the picture placed over the desktop
// color, as an opaque image the output's size. The Scene copies it pixel for pixel wherever no
// window covers, which costs about what filling with the color does. Drawing the picture scaled on
// every pass would cost some forty times that on the CPU; see Scene::show.
//
// These take as long as the disk and the picture do, some tenths of a second for a large one, so
// the compositor calls them on a worker. They may run on any thread.

// Files larger than this are not read.
constexpr size_t kLargestWallpaperFile = 64 << 20;

// Pictures that would decode to more pixels than this are refused rather than allocated, after a
// JPEG's reduction (see composeWallpaper). 2^25 pixels is 128 MB at four bytes each.
constexpr uint64_t kLargestWallpaperPixels = uint64_t(1) << 25;

// An image file's bytes, or null with the reason in `why`.
sk_sp<SkData> readWallpaper(const std::string &path, std::string &why);

// Decodes `encoded`, as PNG, JPEG or BMP, upright by its EXIF orientation, and composes it for
// `output` over `color` (0x00RRGGBB). A JPEG is decoded reduced, by libjpeg-turbo's eighths, as far
// as the placement allows without enlarging it again. A picture that will not decode or is too
// large gives null, with the reason in `why`.
sk_sp<SkImage> composeWallpaper(sk_sp<SkData> encoded, const Output &output,
                                ui::Wallpaper::Placement placement, uint32_t color,
                                std::string &why);

// Composes a decoded picture. Fill, fit and stretch scale it to the output; center and tile draw
// one picture pixel per logical unit. Scaling filters linearly between mipmap levels, and
// transparent pixels show the color. Null only if the output's pixels cannot be allocated.
sk_sp<SkImage> composeWallpaper(const sk_sp<SkImage> &picture, const Output &output,
                                ui::Wallpaper::Placement placement, uint32_t color);
} // namespace desktop::compositor
