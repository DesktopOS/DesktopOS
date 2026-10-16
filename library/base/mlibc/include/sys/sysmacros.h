/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Device number macros
 *   Desktop Base Library
 **********************************************************/
#pragma once

// A C library header that mlibc ships only with its Linux option, so the port supplies it beside
// its abi-bits, as that option defines it. Device numbers mean nothing here yet; ports such as
// libdrm use these to take them apart.
#include <bits/sysmacros.h>

#define major(dev) __mlibc_dev_major(dev)
#define minor(dev) __mlibc_dev_minor(dev)
#define makedev(major, minor) __mlibc_dev_makedev(major, minor)
