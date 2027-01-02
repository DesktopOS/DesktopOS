/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Names of four letters in Apple's firmware
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>

namespace desktop::rtkit {
// Such a name as the number it is, whose highest byte is the first letter.
constexpr uint32_t letters(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}
} // namespace desktop::rtkit
