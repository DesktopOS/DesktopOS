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
#include <exception>
#include <open/instance.h>
#include <utility>

namespace desktop::open {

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
