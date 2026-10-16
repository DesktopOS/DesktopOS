/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The published time zone
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// The read-only page the Time service publishes the system's time zone in, which every program's C
// library maps once and reads before each local time conversion. See services/time.md.
//
// The service rewrites it in place when the zone changes, under a sequence count: odd while it
// writes, and one more when it has finished. A reader takes the count, copies what it needs, and
// keeps the copy only if the count was even and has not changed since.
struct PublishedZone {
  uint32_t sequence;

  // Bytes of `data` in use: the zone's TZif file, or none for UTC.
  uint32_t length;

  // The zone's name, such as America/New_York, terminated.
  char name[120];

  uint8_t data[16384 - 128];
};

static_assert(sizeof(PublishedZone) == 16384);
} // namespace desktop::base
