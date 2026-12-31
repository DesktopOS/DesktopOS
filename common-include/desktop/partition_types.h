/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Partition types
 *   Desktop Common Headers
 **********************************************************/
#pragma once

// The types of the partitions DesktopOS uses, as a GUID partition table gives them, in lowercase
// canonical form. See services/storage.md#partition-types.
namespace desktop {

inline constexpr const char *kEfiPartitionType = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";

// DesktopOS's own: a system slot, which an install writes a system volume into, and a partition for
// any other desktopfs volume. tools/gpt.py has them too, and all have to match.
inline constexpr const char *kSystemPartitionType = "5a9fa894-b111-413e-a052-d2592dcaf516";
inline constexpr const char *kVolumePartitionType = "c7310633-82f0-489a-88a6-26c6c7c11655";
} // namespace desktop
