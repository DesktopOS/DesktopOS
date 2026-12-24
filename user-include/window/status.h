/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a window or a bar item says about itself
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <vector>

// The record of library/window/status.capnp as plain values, with the rules for what one may hold.
// Header-only, so a program's description of its status can be tested on the build machine. See
// services/status.md.
namespace desktop::window {

// In order of urgency. status.capnp says what each means.
enum class StatusState : uint8_t { kNone, kWorking, kNew, kFailed, kWaiting, kCritical };

enum class StatusKind : uint8_t { kOther, kCall, kAlarm };

struct StatusAction {
  std::string id;
  std::string title;

  bool operator==(const StatusAction &) const = default;
};

struct Status {
  StatusState state = StatusState::kNone;
  std::string line;
  // How far along a working status is, from 0 to 1, or none where that is not known.
  std::optional<float> progress;
  // Of a time-critical status.
  StatusKind kind = StatusKind::kOther;
  std::vector<StatusAction> actions;

  bool operator==(const Status &) const = default;
};

// The most bytes in a status's line and in a button's title, and the most buttons it has.
inline constexpr size_t kMaximumStatusLine = 160;
inline constexpr size_t kMaximumStatusTitle = 32;
inline constexpr size_t kMaximumStatusActions = 3;

// The most bytes in a button's id, which is a command's.
inline constexpr size_t kMaximumStatusAction = 64;

// Whether a person looking at the window ends the state, as it does one that only says there is
// something to see.
constexpr bool endsOnceSeen(StatusState state) {
  return state == StatusState::kNew || state == StatusState::kFailed;
}

// Whether the state asks for a person rather than telling them something.
constexpr bool asksForPerson(StatusState state) {
  return state == StatusState::kWaiting || state == StatusState::kCritical;
}

// Text shown on one line holds no control characters, C1's among them.
inline bool singleLine(std::string_view text) {
  for (size_t offset = 0; offset < text.size();) {
    auto character = text::next(text, offset);
    if (character < 0x20 || (character >= 0x7f && character < 0xa0)) {
      return false;
    }
  }
  return true;
}

// Why a status cannot be shown, if it cannot.
enum class StatusProblem : uint8_t { kNone, kInvalid, kNotText };

// Checks a status against the rules status.capnp gives.
inline StatusProblem problemOf(const Status &status) {
  if (status.state > StatusState::kCritical || status.kind > StatusKind::kAlarm ||
      status.line.size() > kMaximumStatusLine || status.actions.size() > kMaximumStatusActions ||
      (status.progress && !(*status.progress >= 0 && *status.progress <= 1))) {
    return StatusProblem::kInvalid;
  }
  if (!text::valid(status.line)) {
    return StatusProblem::kNotText;
  }
  if (!singleLine(status.line)) {
    return StatusProblem::kInvalid;
  }
  for (const auto &action : status.actions) {
    auto named = !action.id.empty() && action.id.size() <= kMaximumStatusAction &&
                 std::ranges::all_of(action.id, [](char c) {
                   return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
                 });
    if (!named || action.title.empty() || action.title.size() > kMaximumStatusTitle ||
        std::ranges::count(status.actions, action.id, &StatusAction::id) > 1) {
      return StatusProblem::kInvalid;
    }
    if (!text::valid(action.title)) {
      return StatusProblem::kNotText;
    }
    if (!singleLine(action.title)) {
      return StatusProblem::kInvalid;
    }
  }
  return StatusProblem::kNone;
}

// Whether a character draws nothing of its own, but can make the text around it read as something
// else: those that set the direction of what follows, and other invisible ones. The joiners are not
// among them, since writing and emoji need them.
constexpr bool misleads(char32_t character) {
  return character == 0xad || character == 0x61c || character == 0x200b || character == 0x200e ||
         character == 0x200f || (character >= 0x202a && character <= 0x202e) ||
         (character >= 0x2060 && character <= 0x206f) || character == 0xfeff ||
         (character >= 0xe0000 && character <= 0xe007f);
}

// `text` as a status can hold it in `most` bytes: malformed bytes replaced, characters that would
// mislead left out, runs of spaces and control characters made one space, none at either end, and
// cut between characters with an ellipsis where it is too long.
inline std::string statusText(std::string_view text, size_t most = kMaximumStatusLine) {
  constexpr std::string_view kEllipsis = "\u2026";
  std::string line;
  // How much of the line leaves room for the ellipsis.
  size_t fits = 0;
  bool space = false;
  for (size_t offset = 0; offset < text.size();) {
    auto character = text::next(text, offset);
    if (character <= 0x20 || (character >= 0x7f && character <= 0xa0)) {
      space = !line.empty();
      continue;
    }
    if (misleads(character)) {
      continue;
    }
    auto before = line.size();
    if (space) {
      line += ' ';
      space = false;
    }
    text::append(line, character);
    if (line.size() > most) {
      line.resize(std::min(before, fits));
      line += kEllipsis;
      return line;
    }
    if (line.size() + kEllipsis.size() <= most) {
      fits = line.size();
    }
  }
  return line;
}

} // namespace desktop::window
