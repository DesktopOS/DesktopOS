/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Finding the framework's pictures
 *   Desktop UI Library
 **********************************************************/
#include <icons/controls.h>
#include <ui/paint.h>

// Separate from paint.cpp because it opens a file, which the build machine's tests cannot; they
// read the compiled set themselves and use the constructor.
namespace desktop::ui {
Pictures Pictures::installed() {
  auto set = drawing::Icons::open(icons::controls::kSet);
  return set ? Pictures(*set) : Pictures();
}
} // namespace desktop::ui
