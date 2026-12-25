/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A program's places for pictures
 *   Desktop Camera Service
 **********************************************************/
#pragma once
#include <base/places.h>
#include <cstdint>

namespace desktop::cameras {

struct Picture {
  uint32_t place = 0;
  uint32_t length = 0;
  uint64_t time = 0;
  uint64_t sequence = 0;

  bool operator==(const Picture &) const = default;
};

// One being read and two waiting.
inline constexpr uint32_t kPlaces = 3;

// Which of the places a program was given hold pictures (services/cameras/cameras.capnp's start).
using Pool = base::Places<Picture, kPlaces>;
} // namespace desktop::cameras
