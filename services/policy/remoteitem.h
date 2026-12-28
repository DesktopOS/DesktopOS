/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Who is logged in, on the bar
 *   Policy Service
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The bar item that shows who is logged in from another computer while anyone is. Kept apart from
// the service, so what it says is tested on the build machine. See
// services/policy.md#who-is-logged-in.
namespace desktop::policy {

struct RemoteSession {
  uint64_t session = 0;

  // The key it logged in with and that key's name, the address it came from, and when it began, in
  // seconds since 1970.
  std::string key;
  std::string name;
  std::string address;
  int64_t began = 0;
};

// The item for `sessions`, oldest first, not shown while there are none.
bar::State remoteItem(const std::vector<RemoteSession> &sessions);

// The session that choosing the item's entry `entry` ends, if that is what it does.
std::optional<uint64_t> sessionOf(std::string_view entry);
} // namespace desktop::policy
