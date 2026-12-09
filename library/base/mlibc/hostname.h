/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system's host name
 *   Desktop Base Library
 **********************************************************/
#pragma once

#include <base/region.h>

namespace mlibc {
// The host name gethostname() and uname() give, terminated: the network settings' as the Time
// service publishes it, or desktop while it cannot be had. Defined in time.cpp, beside the rest of
// what the C library reads from the Time service's page. See services/network.md#the-host-name.
void systemHostName(char (&name)[sizeof(desktop::base::PublishedRegion::host)]);
} // namespace mlibc
