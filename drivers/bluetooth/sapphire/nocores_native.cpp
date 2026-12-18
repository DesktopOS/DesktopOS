/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   No core dumps from the tests on a Linux build machine
 *   Desktop Drivers
 **********************************************************/
#include <sys/resource.h>

// Sapphire's death tests abort on purpose, dozens of times. Where the kernel pipes core dumps to a
// program, as Ubuntu's does to Apport, each abort waits about a second for it, and a limit of zero
// does not stop that. A limit of exactly one byte does: the kernel (fs/coredump.c) takes it for the
// program's own crash and makes no dump. The children the death tests fork inherit it.
namespace {
[[maybe_unused]] const bool kNoCores = [] {
  rlimit limit{};
  if (::getrlimit(RLIMIT_CORE, &limit) != 0) {
    return false;
  }
  limit.rlim_cur = 1;
  return ::setrlimit(RLIMIT_CORE, &limit) == 0;
}();
} // namespace
