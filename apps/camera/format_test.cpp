/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Choosing a camera's format
 *   Desktop Camera Application
 **********************************************************/
#include "format.h"

#include <cstdio>

// Which format the Camera application and `cam` use when nobody chose one, on the build machine,
// for the formats laptops' cameras have.
namespace {
using namespace desktop::camera;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

Format format(Encoding encoding, uint32_t width, uint32_t height, double rate) {
  return {encoding, width, height, {static_cast<uint32_t>(1e6 / rate)}, false, true};
}
} // namespace

int main() {
  // A USB 2 camera: uncompressed pictures are smooth only while they are small.
  std::vector<Format> laptop{
      format(Encoding::kMjpeg, 1280, 720, 30), format(Encoding::kMjpeg, 640, 480, 30),
      format(Encoding::kYuyv, 1280, 720, 10),  format(Encoding::kYuyv, 640, 480, 30),
      format(Encoding::kMjpeg, 1920, 1080, 5),
  };
  check(choose(laptop) == 0, "the largest smooth size is used");
  check(choose(laptop, 640, 480) == 3, "a format that needs no decoding is used where both do");
  check(choose(laptop, 1920, 1080) == 4, "a size asked for is used though it is slow");
  check(!choose(laptop, 800, 600), "a size the camera has not is refused");

  std::vector<Format> slow{format(Encoding::kYuyv, 1280, 720, 5),
                           format(Encoding::kYuyv, 640, 480, 15)};
  check(choose(slow) == 1, "without a smooth format the fastest is used");
  std::vector<Format> fast{format(Encoding::kMjpeg, 640, 480, 60),
                           format(Encoding::kMjpeg, 1280, 720, 30)};
  check(choose(fast) == 1, "size matters more than a rate past smooth");
  check(!choose({}), "a camera without formats has none to use");

  auto sizes = sizesOf(laptop);
  check((sizes.size() == 3) && (sizes[0] == Size{1920, 1080}) && (sizes[2] == Size{640, 480}),
        "each size is listed once, largest first");
  if (!failures) {
    printf("Camera format tests passed.\n");
  }
  return failures ? 1 : 0;
}
