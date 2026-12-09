/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The published time zone, locale, host name and user name
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace desktop::base {

// The read-only page the Time service publishes the system's time zone, locale, host name and user
// name in, which every program's C library maps once and reads before each local time conversion,
// when setlocale() takes the system's locale, for gethostname() and uname(), and for getpwuid() and
// the rest of the user database. See services/time.md, services/network.md#the-host-name and
// services/storage.md#the-user-name.
//
// The service rewrites it in place when any of them changes, under a sequence count: odd while it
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

  // The host name the system.network settings give, terminated.
  char host[64];

  // The user name the user volume's label makes, terminated; see <base/username.h>.
  char user[64];

  uint8_t data[16384 - 320];
};

static_assert(sizeof(PublishedRegion) == 16384);
} // namespace desktop::base
