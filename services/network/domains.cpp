/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Domain names
 *   Desktop Network Service
 **********************************************************/
#include "domains.h"

#include <algorithm>

namespace desktop::network {
namespace {
constexpr size_t kMaxName = 253;
constexpr size_t kMaxLabel = 63;
} // namespace

bool normalizeName(std::string &name) {
  if (!name.empty() && name.back() == '.') {
    name.pop_back();
  }
  if (name.empty() || name.size() > kMaxName) {
    return false;
  }

  size_t label = 0;
  for (auto &character : name) {
    auto byte = static_cast<unsigned char>(character);
    if (character == '.') {
      if (!label) {
        return false;
      }
      label = 0;
      continue;
    }
    if (byte <= ' ' || byte == 0x7f || ++label > kMaxLabel) {
      return false;
    }
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character - 'A' + 'a');
    }
  }
  return label != 0;
}

size_t longestDomain(std::string_view name, const std::vector<std::string> &domains) {
  size_t longest = 0;
  for (const auto &domain : domains) {
    if (domain.size() <= longest || !name.ends_with(domain)) {
      continue;
    }
    // A whole label of the name's has to end where the domain starts.
    if (name.size() == domain.size() || name[name.size() - domain.size() - 1] == '.') {
      longest = domain.size();
    }
  }
  return longest;
}

std::vector<std::string> namesFor(const std::string &name, bool whole,
                                  const std::vector<std::string> &search) {
  std::vector<std::string> names;
  if (!whole && name.find('.') == std::string::npos) {
    for (const auto &domain : search) {
      auto under = name + "." + domain;
      if (under.size() <= kMaxName && std::find(names.begin(), names.end(), under) == names.end()) {
        names.push_back(std::move(under));
      }
    }
  }
  names.push_back(name);
  return names;
}
} // namespace desktop::network
