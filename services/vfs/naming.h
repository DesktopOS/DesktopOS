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

// What to call a volume's mount point, given what the volume calls itself and what is already
// mounted.
//
// `LABEL`, then `LABEL (2)`, `LABEL (3)`. Collisions are found without regard to case, because the
// namespace matches names that way and a mount point nobody could name twice would be no better
// than one nobody could name at all.
//
// **Which duplicate gets the (2) follows the order volumes were enumerated in**, and that order is
// a property of the machine rather than of the disks: the same volume is block/1 on the PC and
// block/0 on the virt board. So these names are stable only while labels are unique. The fix, when
// something depends on it, is to order duplicates by the volume serial the boot block carries --
// which is deterministic and travels with the disk. Nothing depends on it yet.
//
// A pure function of its arguments so it can be tested on the build machine rather than by booting.
std::string mountPointName(std::string_view label, const std::vector<std::string> &taken);
} // namespace desktop::vfs
