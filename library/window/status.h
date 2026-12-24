/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A status on the wire
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <cstdint>
#include <status.capnp.h>
#include <window/status.h>

namespace desktop::window {

// The enumerations are declared in the same order on both sides. A value past the last, which a
// message can hold, is kept, for problemOf to refuse.
inline void write(const Status &status, ::StatusRecord::Builder into) {
  auto text = [](const std::string &value) {
    return capnp::Text::Reader(value.data(), value.size());
  };
  into.setState(static_cast<::StatusState>(status.state));
  into.setLine(text(status.line));
  into.setProgress(status.progress.value_or(-1));
  into.setKind(static_cast<::StatusKind>(status.kind));
  auto actions = into.initActions(static_cast<unsigned>(status.actions.size()));
  for (unsigned index = 0; index < actions.size(); ++index) {
    actions[index].setId(text(status.actions[index].id));
    actions[index].setTitle(text(status.actions[index].title));
  }
}

inline Status read(::StatusRecord::Reader from) {
  auto narrowed = [](auto value) {
    return static_cast<uint8_t>(std::min<uint16_t>(static_cast<uint16_t>(value), UINT8_MAX));
  };
  Status status;
  status.state = static_cast<StatusState>(narrowed(from.getState()));
  status.line.assign(from.getLine().cStr(), from.getLine().size());
  if (!(from.getProgress() < 0)) {
    status.progress = from.getProgress();
  }
  status.kind = static_cast<StatusKind>(narrowed(from.getKind()));
  // One past the most is enough for problemOf to refuse a list of any length.
  for (unsigned index = 0;
       index < from.getActions().size() && index <= static_cast<unsigned>(kMaximumStatusActions);
       ++index) {
    auto action = from.getActions()[index];
    status.actions.push_back({std::string(action.getId().cStr(), action.getId().size()),
                              std::string(action.getTitle().cStr(), action.getTitle().size())});
  }
  return status;
}

} // namespace desktop::window
