/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Permission bits
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <stdint.h>

// Permission bits as file systems report and store them, in services/filesystem.capnp's `mode`:
// what st_mode holds below its type. Every file belongs to the one user, and only the owner's read,
// write and execute bits are checked. See services/files.md#permissions.
namespace desktop::filesystem {

// Every bit a mode may hold: setuid, setgid and sticky, then read, write and execute for the
// owner, the group and everyone.
constexpr uint16_t kModeBits = 07777;

// The owner's bits, the ones that are checked.
constexpr uint16_t kOwnerRead = 0400;
constexpr uint16_t kOwnerWrite = 0200;
constexpr uint16_t kOwnerExecute = 0100;

// What POSIX's mkdir and open make with the usual umask, which is what a writer that has no mode to
// give uses; a symbolic link's, which nothing changes; and a local socket's name's.
constexpr uint16_t kDirectoryMode = 0755;
constexpr uint16_t kFileMode = 0644;
constexpr uint16_t kLinkMode = 0777;
constexpr uint16_t kSocketMode = 0755;
} // namespace desktop::filesystem
