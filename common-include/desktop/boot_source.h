/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the system was started from
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <stdint.h>

// Compiled into the EFI loader as well, so it may only use fixed-width integers.
namespace desktop {

// SystemBootSource::triesLeft when the loader is not counting this build's boots.
inline constexpr uint32_t kBootUncounted = ~uint32_t{0};

// SystemBootSource::flags: this build was started by the loader of the build installed after it,
// whose boots ran out.
inline constexpr uint32_t kBootFellBack = 1;

// Where the boot loader was read from, and its count of this build's boots, as systemBootSource
// reports them. See kernel/boot.md#falling-back.
struct SystemBootSource {
  // The unique GUID of the GPT partition, in the byte order the partition entry stores it, and the
  // loader's directory there with '/' separators, such as "/EFI/DesktopOS", NUL-terminated. Both
  // zero for a network boot.
  uint8_t partition[16];
  char directory[64];

  // Boots this build has left to reach the desktop before the loader starts the previous build
  // instead, or kBootUncounted.
  uint32_t triesLeft;
  uint32_t flags;
};
} // namespace desktop
