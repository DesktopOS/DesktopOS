/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's applications in the launcher
 *   Desktop VM Manager
 **********************************************************/
#include "applications.h"
#include "../agent.h"
#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/timer.h>
#include <chrono>
#include <ctype.h>
#include <open.rpc.h>
#include <open/intent.h>
#include <utility>

namespace desktop::vms::worker {
namespace {
// How long a window waits for the agent to tell of the applications, once.
constexpr auto kTellingWait = std::chrono::seconds(2);

// The most there may be, beyond which the agent's say is not believed.
constexpr size_t kMost = 1024;

bool sameName(std::string_view left, std::string_view right) {
  return std::ranges::equal(
      left, right, [](unsigned char a, unsigned char b) { return tolower(a) == tolower(b); });
}
} // namespace

void Applications::add(std::string_view payload) {
  agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
  auto texts = [&] {
    std::vector<std::string> found;
    for (auto count = reader.u32(); count && !reader.failed(); --count) {
      found.emplace_back(reader.text());
    }
    return found;
  };
  Application told;
  told.id = reader.text();
  told.name = reader.text();
  told.keywords = texts();
  told.windows = texts();
  told.types = texts();
  told.schemes = texts();
  for (auto count = reader.u32(); count && !reader.failed(); --count) {
    auto side = reader.u32();
    if (!side || (side > open::kMaximumEntryPicture)) {
      break;
    }
    told.icon.push_back({side, std::string(reader.bytes(size_t{side} * side * 4))});
  }
  if (reader.failed() || told.id.empty() || (arriving_.size() >= kMost)) {
    base::logWarning("Linux's agent told of an application that makes no sense.");
    return;
  }
  arriving_.push_back(std::move(told));
}

void Applications::all() {
  if (keepsNone_) {
    arriving_.clear();
    return;
  }
  known_ = std::exchange(arriving_, {});
  ready_ = true;
  told_.notify();
  stale_ = true;
  if (!keeping_) {
    keeping_ = true;
    executor_.spawn(keep());
  }
}

base::Async<std::string> Applications::entryFor(std::string name) {
  if (name.empty() || !co_await beTold()) {
    co_return name;
  }
  const auto *found = find(name);
  co_return found ? found->id : name;
}

base::Async<std::string> Applications::entryAmong(std::vector<std::string> names) {
  if (co_await beTold()) {
    for (const auto &name : names) {
      if (const auto *found = find(name); found && !name.empty()) {
        co_return found->id;
      }
    }
  }
  co_return std::string();
}

base::Async<bool> Applications::beTold() {
  if (keepsNone_) {
    co_return false;
  }
  if (!ready_ && !waiting_) {
    waiting_ = true;
    executor_.spawn(endWait());
  }
  while (!ready_) {
    co_await told_;
  }
  co_return true;
}

// The likeliest name of any before a likely one of another.
const Applications::Application *Applications::find(std::string_view name) const {
  size_t longest = 0;
  for (const auto &application : known_) {
    longest = std::max(longest, application.windows.size());
  }
  for (size_t index = 0; index < longest; ++index) {
    for (const auto &application : known_) {
      if ((index < application.windows.size()) && sameName(application.windows[index], name)) {
        return &application;
      }
    }
  }
  return nullptr;
}

base::Task Applications::endWait() {
  auto timer = base::Timer::create();
  timer.setAfter(kTellingWait);
  co_await base::Awaitable(executor_, timer.handle());
  ready_ = true;
  told_.notify();
}

base::Task Applications::keep() {
  while (stale_) {
    stale_ = false;
    if (!co_await keepAll(known_)) {
      break;
    }
  }
  keeping_ = false;
}

// Has the Open service keep an entry for each, and no other for Linux. False if it cannot be asked.
base::Async<bool> Applications::keepAll(std::vector<Application> applications) {
  if (!transport_ || transport_->finished()) {
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      base::logWarning("Linux's applications are not in the launcher, as the Open service is "
                       "unavailable (%d).",
                       static_cast<int>(opened.status()));
      co_return false;
    }
    transport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                     rpc::Open::kInterfaceId);
    transport_->start();
  }
  rpc::Open::Client service(*transport_);

  // Those kept before this worker started are forgotten if they are no longer there.
  std::vector<std::string> gone;
  if (!asked_) {
    auto answer = co_await service.entriesRequest().send();
    if (!answer.ok()) {
      base::logWarning("Linux's applications are not in the launcher (%d).",
                       static_cast<int>(answer.status()));
      co_return false;
    }
    asked_ = true;
    for (auto entry : answer.results().getEntries()) {
      gone.emplace_back(entry.getId().cStr());
    }
  }
  for (const auto &entry : kept_) {
    gone.push_back(entry.id);
  }
  std::erase_if(gone, [&](const std::string &id) {
    return std::ranges::contains(applications, id, &Application::id);
  });
  for (const auto &id : gone) {
    auto request = service.forgetEntryRequest();
    request.setId(id.c_str());
    // One a person removed is gone already.
    (void)co_await request.send();
    std::erase_if(kept_, [&](const Application &entry) { return entry.id == id; });
  }

  for (auto &application : applications) {
    if (std::ranges::contains(kept_, application)) {
      continue;
    }
    auto status = co_await keepOne(application, application.name);
    // A program of the system's has the name.
    if (status == SystemCallError::kExists) {
      status = co_await keepOne(application, application.name + " (Linux)");
    }
    if (status != SystemCallError::kSuccess) {
      base::logWarning("Linux's %s is not in the launcher (%d).", application.id.c_str(),
                       static_cast<int>(status));
      continue;
    }
    std::erase_if(kept_, [&](const Application &entry) { return entry.id == application.id; });
    kept_.push_back(std::move(application));
  }
  co_return true;
}

base::Async<SystemCallError> Applications::keepOne(const Application &application,
                                                   const std::string &name) {
  rpc::Open::Client service(*transport_);
  auto request = service.keepEntryRequest();
  auto entry = request.initEntry();
  entry.setId(application.id.c_str());
  entry.setName(name.c_str());
  auto fill = [](auto list, const std::vector<std::string> &texts) {
    for (unsigned index = 0; index < list.size(); ++index) {
      list.set(index, texts[index].c_str());
    }
  };
  auto count = [](const std::vector<std::string> &texts) {
    return static_cast<unsigned>(texts.size());
  };
  entry.initArguments(1).set(0, application.id.c_str());
  fill(entry.initKeywords(count(application.keywords)), application.keywords);
  fill(entry.initTypes(count(application.types)), application.types);
  fill(entry.initSchemes(count(application.schemes)), application.schemes);
  auto icon = entry.initIcon(static_cast<unsigned>(
      std::min<size_t>(application.icon.size(), open::kMaximumEntryPictures)));
  for (unsigned index = 0; index < icon.size(); ++index) {
    const auto &picture = application.icon[index];
    icon[index].setWidth(picture.side);
    icon[index].setHeight(picture.side);
    icon[index].setPixels(kj::arrayPtr(
        reinterpret_cast<const unsigned char *>(picture.pixels.data()), picture.pixels.size()));
  }
  auto answer = co_await request.send();
  co_return answer.status();
}
} // namespace desktop::vms::worker
