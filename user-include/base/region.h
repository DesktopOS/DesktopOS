/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The published time zone and locale
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// The read-only page the Time service publishes the system's time zone and locale in, which every
// program's C library maps once and reads before each local time conversion and when setlocale()
// takes the system's locale. See services/time.md.
//
// The service rewrites it in place when either changes, under a sequence count: odd while it
// writes, and one more when it has finished. A reader takes the count, copies what it needs, and
// keeps the copy only if the count was even and has not changed since.
struct PublishedRegion {
  uint32_t sequence;

  // Bytes of `data` in use: the zone's TZif file, or none for UTC.
  uint32_t length;

  // The zone's name, such as America/New_York, terminated.
  char name[120];

  // The C library's name for the locale the region settings choose, such as en_US.UTF-8 or
  // de_DE.UTF-8@h23, terminated. See library/locale.md#the-c-library.
  char locale[64];

  uint8_t data[16384 - 192];
};

static_assert(sizeof(PublishedRegion) == 16384);
} // namespace desktop::base
