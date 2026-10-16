/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running a file system service
 *   Desktop File System Library
 **********************************************************/
#pragma once
// For the declaration of main (see the note there): -ffreestanding treats main as ordinary and
// mangled, so that declaration fixes its signature.
#include <base/process.h>
#include <filesystem/format.h>
#include <functional>
#include <memory>

namespace desktop::filesystem {

// Everything a file system service does besides the format itself.
//
// That is nearly everything: opening the partition layer, answering probe and mount, mounting a
// volume once and returning the same root afterwards, and narrowing mounts that ask for less than
// the device allows. None of it depends on the on-disk format, so each format does not repeat it,
// and a new format is just a decoder and a manifest entry (see services/files.md).
//
// `what` names the format in logs. `make` creates a new Format per volume, since a mounted one
// holds what it read while probing.
Export int serve(const char *what, const std::function<std::unique_ptr<Format>()> &make);
} // namespace desktop::filesystem
