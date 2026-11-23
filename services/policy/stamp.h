/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed bundles' stamps
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <string>

// What the Policy service keeps of an installed bundle each time it is opened, and compares at the
// next opening to tell whether anything in it changed since. See
// services/policy.md#changed-applications.
namespace desktop::policy {

// A SHA-256, in hex, over every name under `bundle`, an absolute path in this process's namespace
// such as /User/Apps/Doom: each one's path within the bundle, kind and mode; a file's inode, length
// and version (File.version), or its modification time where its file system keeps no version; and
// a link's text, which is not followed. Names are taken in byte order and directories walked into,
// so the stamp does not depend on how a directory lists them. Empty if the bundle could not be
// walked, or holds more than a walk takes. Blocks the calling thread: each name costs a call or two
// to its file system.
std::string stampOf(const std::string &bundle);
} // namespace desktop::policy
