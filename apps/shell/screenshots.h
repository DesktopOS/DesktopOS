/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Saving screenshots
 *   Desktop Shell
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <cstdint>
#include <ctime>
#include <display/color.h>
#include <string>
#include <string_view>

// Where the Shell saves a screenshot and how. See apps/shell/README.md#screenshots.
namespace desktop::shell::screenshots {

// A picture as Compositor.screenshot answers it: premultiplied pixels, little-endian 0xAARRGGBB,
// with sRGB's curve and `primaries`.
struct Picture {
  base::Pageset pages;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  display::color::Primaries primaries;
};

// The folder the setting names, with a leading `~` the home folder: `home`, or where that is empty
// the system's. A relative path is in the home folder, and an empty one is the default.
std::string folderOf(std::string_view setting, std::string_view home);

// The name a picture taken at `when`, in local time, is saved under: the date and time, so names
// sort as the pictures were taken, with no colon, which FAT cannot hold; and ` 2` and so on after
// it for an `attempt` past the first.
std::string nameOf(const std::tm &when, int attempt);

// What came of saving one: its path, or the error, as errno has it.
struct Saved {
  std::string path;
  int error = 0;
};

// Encodes `picture` as a PNG that says what its colors are, and saves it in `folder`, which is made
// if it is not there, under a name of its own for `when`. Takes as long as compressing the picture
// does, so not on the executor's thread.
Saved save(const Picture &picture, const std::string &folder, const std::tm &when);
} // namespace desktop::shell::screenshots
