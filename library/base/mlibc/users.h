/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system's user name
 *   Desktop Base Library
 **********************************************************/
#pragma once

#include <base/region.h>

namespace mlibc {
// The user name getpwuid(), getlogin() and the rest give, terminated: the one the user volume's
// label makes as the Time service publishes it, or user while it cannot be had. Defined in
// time.cpp, beside the rest of what the C library reads from the Time service's page. See
// services/storage.md#the-user-name.
void systemUserName(char (&name)[sizeof(desktop::base::PublishedRegion::user)]);
} // namespace mlibc
