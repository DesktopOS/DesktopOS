/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// Chooses LABEL, LABEL (2), LABEL (3), etc., with case-insensitive collision checks.
// Suffixes depend on enumeration order; use volume identity when a stable reference
// is required. This function performs no I/O.
std::string mountPointName(std::string_view label, const std::vector<std::string> &taken);
} // namespace desktop::vfs
