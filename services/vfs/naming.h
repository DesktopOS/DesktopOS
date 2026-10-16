/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Mount point naming
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace desktop::vfs {

// What a volume with no label of its own is called. It then collides and disambiguates like any
// other name, so two unlabelled volumes are "Untitled" and "Untitled (2)" without a second rule.
inline constexpr const char *kUntitled = "Untitled";

// The name a label gives on its own: trimmed, made one path component, and kUntitled if nothing is
// left. Volumes whose base names match, ignoring case, share a label.
std::string baseName(std::string_view label);

// Chooses a volume's mount point name, with case-insensitive collision checks against `taken`.
//
// A label only this volume has is its name. Otherwise the name says what kind of device it is on,
// `qualifier`, such as "USB": LABEL (USB), then LABEL (USB 2) if that is taken too. `shared` says
// another volume has this label, either named at the same time or already mounted, so this one is
// qualified even where the plain name is free. An empty qualifier, for a device of unknown kind,
// falls back to LABEL, LABEL (2), LABEL (3).
//
// Numbers depend on enumeration order; use volume identity when a stable reference is required.
// This function performs no I/O.
std::string mountPointName(std::string_view label, std::string_view qualifier, bool shared,
                           const std::vector<std::string> &taken);
} // namespace desktop::vfs
