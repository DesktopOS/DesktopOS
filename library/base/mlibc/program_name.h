/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Program name
 *   Desktop Base Library
 **********************************************************/
#pragma once

#include <errno.h>
#include <stdint.h>
#include <string.h>

namespace desktop::base {
// Sets program_invocation_name and program_invocation_short_name from argv[0].
//
// <errno.h> declares both unconditionally, but mlibc assigns them only with its glibc option, which
// this port disables, so without this they stay null and a caller that copies them faults. Called
// from both entry paths before any constructor runs.
inline void recordProgramName(const uintptr_t *entryStack) {
  auto argc = static_cast<int>(*entryStack);
  if (argc <= 0) {
    return;
  }

  auto *name = reinterpret_cast<char *const *>(entryStack + 1)[0];
  if (!name) {
    return;
  }

  program_invocation_name = name;
  auto *slash = strrchr(name, '/');
  program_invocation_short_name = slash ? slash + 1 : name;
}
} // namespace desktop::base
