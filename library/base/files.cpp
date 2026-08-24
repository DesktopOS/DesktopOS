/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Files, as the C library needs them
 *   Desktop Base Library
 **********************************************************/
#include <base/files.h>

namespace desktop::base {
namespace {

// One pointer, set once by whatever library provides files and read by the system dependencies in
// sysdeps.cpp. Not atomic and not locked: it is written before the program's own code runs, from a
// static constructor, and only ever read afterwards.
const FileOperations *Installed = nullptr;
} // namespace

void setFileOperations(const FileOperations *operations) { Installed = operations; }

const FileOperations *fileOperations() { return Installed; }
} // namespace desktop::base
