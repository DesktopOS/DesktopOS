/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Running a file system service
 *   Desktop File System Library
 **********************************************************/
#pragma once
// For the declaration of main, which a program built on this is nothing but: -ffreestanding leaves
// main an ordinary function and so a mangled one, and the declaration there is what agrees its
// signature with the C library's. See the note above it.
#include <base/process.h>
#include <filesystem/format.h>
#include <functional>
#include <memory>

namespace desktop::filesystem {

// Everything a file system service does that is not the format.
//
// Which is nearly all of it: opening the partition layer, answering probe and mount, mounting a
// volume once and handing back the same root afterwards, and narrowing a mount that asked for less
// than the device allows. None of that depends on what is on the disk, so a format that also
// carried a copy of it would be a second place for the mount rules to be wrong -- and the whole
// claim in services/files.md is that a new format is a decoder and a manifest entry.
//
// `what` names the format for the log. `make` is asked for a fresh Format per volume, because a
// mounted one holds what it read while probing.
Export int serve(const char *what, const std::function<std::unique_ptr<Format>()> &make);
} // namespace desktop::filesystem
