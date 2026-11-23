/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Open service's helper
 *   Desktop Open Service
 **********************************************************/
#pragma once
#include <cstdint>

// Sniffer, the helper the Open service runs to read what it does not parse itself: the contents of
// the files whose types it needs. See services/open.md#the-sniffer.
namespace desktop::open {

// Where the helper is installed.
inline constexpr const char *kSnifferProgram = "/Desktop/Tools/Sniffer";

// The startup handle it is given its Examination on, one message written before it starts, and
// answers with its Findings on.
inline constexpr uint32_t kExaminationStartupHandle = 1;

// The most memory, in bytes, it may own: far more than reading the start of each file and matching
// patterns against text needs.
inline constexpr uint64_t kSnifferMemory = 64ull << 20;

} // namespace desktop::open
