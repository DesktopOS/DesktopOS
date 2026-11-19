/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intents
 *   Desktop Open Library
 **********************************************************/
#include <open/intent.h>

#include <base/log.h>
#include <base/process.h>
#include <exception>
#include <open/instance.h>
#include <utility>

namespace desktop::open {

std::optional<Intent> takeIntent() {
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(base::kIntentStartupHandle))));
  if (!channel.valid()) {
    return std::nullopt;
  }

  // One opening, written before the program started, so it is there to read without waiting.
  auto status = SystemCallError::kSuccess;
  auto opening = readOpening(channel, status);
  if (!opening) {
    base::logWarning("The intent this program was opened with could not be read: %ld.",
                     static_cast<long>(status));
    return std::nullopt;
  }
  return std::move(opening->intent);
}

base::Channel sendIntent(const Intent &intent) {
  try {
    auto pair = base::Channel::create();
    if (auto status = writeOpening(pair.first, {.intent = intent});
        status != SystemCallError::kSuccess) {
      base::logWarning("An intent could not be written: %ld.", static_cast<long>(status));
      return base::Channel();
    }
    return std::move(pair.second);
  } catch (const std::exception &thrown) {
    base::logWarning("An intent could not be written: %s.", thrown.what());
    return base::Channel();
  }
}
} // namespace desktop::open
