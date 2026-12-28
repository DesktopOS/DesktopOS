/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Who is logged in, on the bar
 *   Policy Service
 **********************************************************/
#include "remoteitem.h"
#include <charconv>

namespace desktop::policy {
namespace {
constexpr std::string_view kEnd = "end-";

// The most sessions listed, which a menu has room for on any display.
constexpr size_t kMostListed = 16;
} // namespace

bar::State remoteItem(const std::vector<RemoteSession> &sessions) {
  bar::State state;
  if (sessions.empty()) {
    return state;
  }
  state.shown = true;
  state.name = "Remote Login";
  state.icon.set = "Controls.icons";
  state.icon.name = "remote";
  state.tooltip = (sessions.size() == 1)
                      ? sessions.front().name + " is logged in"
                      : std::to_string(sessions.size()) + " computers are logged in";
  state.popup = bar::Popup::Menus;

  bar::Menu menu{"sessions", {}, 0, 0};
  for (const auto &session : sessions) {
    if (menu.entries.size() >= 2 * kMostListed) {
      break;
    }
    auto number = std::to_string(session.session);
    auto who = bar::Entry::note("session-" + number, session.name);
    who.detail = session.address;
    menu.entries.push_back(std::move(who));
    menu.entries.push_back(bar::Entry::action(std::string(kEnd) + number, "End"));
  }
  state.menus.push_back(std::move(menu));
  return state;
}

std::optional<uint64_t> sessionOf(std::string_view entry) {
  if (!entry.starts_with(kEnd)) {
    return std::nullopt;
  }
  entry.remove_prefix(kEnd.size());
  uint64_t session = 0;
  auto [end, problem] = std::from_chars(entry.data(), entry.data() + entry.size(), session);
  if ((problem != std::errc()) || (end != entry.data() + entry.size())) {
    return std::nullopt;
  }
  return session;
}
} // namespace desktop::policy
