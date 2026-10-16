/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Files, as the C library needs them
 *   Desktop Base Library
 **********************************************************/
#include <base/files.h>

namespace desktop::base {
namespace {

// Set once by the library that provides files, and read by the sysdeps in sysdeps.cpp. Neither
// atomic nor locked: it is written by a static constructor before the program's code runs, and only
// read afterward.
const FileOperations *Installed = nullptr;
} // namespace

void setFileOperations(const FileOperations *operations) { Installed = operations; }

const FileOperations *fileOperations() { return Installed; }
} // namespace desktop::base
