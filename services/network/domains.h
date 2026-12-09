/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Domain names
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Which domain a name is in, and which names a short one may stand for. Kept free of lwIP so the
// host test can check it. See services/network.md#name-resolution.
namespace desktop::network {

// Lowercases a name and drops one trailing dot. False if it cannot be a DNS name: empty labels,
// labels over 63 bytes, more than 253 bytes, or spaces and control characters. Every other function
// here takes names this has been over.
bool normalizeName(std::string &name);

// The length of the longest of `domains` that `name` is, or is under, or zero if it is in none.
size_t longestDomain(std::string_view name, const std::vector<std::string> &domains);

// The names to look up for `name`, in order. One without a dot is looked up in each domain of
// `search` first, and then as it is. Any other stands only for itself, as does one that was given
// with a trailing dot, which is what `whole` says.
std::vector<std::string> namesFor(const std::string &name, bool whole,
                                  const std::vector<std::string> &search);
} // namespace desktop::network
