/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keeping what brings programs back to their windows
 *   Desktop Core Program
 **********************************************************/
#include "restores.h"
#include "../../library/window/restore.h"
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <policy.rpc.h>

namespace desktop::compositor {

void RestoreRecords::keep(const std::string &application, window::Restore restore) {
  Name name{application, restore.id};
  pending_[std::move(name)] = std::move(restore);
  changed();
}

void RestoreRecords::forget(const std::string &application, const std::string &id) {
  pending_[{application, id}] = std::nullopt;
  changed();
}

void RestoreRecords::retain(std::vector<Name> windows) {
  retained_ = std::move(windows);
  changed();
}

void RestoreRecords::changed() {
  if (waiting_) {
    return;
  }
  try {
    if (!timer_.valid()) {
      timer_ = base::Timer::create();
    }
    timer_.setAfter(kDelay, kDelay / 10);
  } catch (const std::exception &thrown) {
    base::logWarning("Could not make the timer what windows hold is kept by: %s.", thrown.what());
    return;
  }
  waiting_ = true;
  executor_.spawn(sendLater());
}

base::Task RestoreRecords::sendLater() {
  (void)co_await base::Awaitable(executor_, timer_.handle());
  waiting_ = false;
  (void)co_await send();
}

base::Async<bool> RestoreRecords::flush() { co_return co_await send(); }

base::Async<bool> RestoreRecords::send() {
  auto turn = co_await sending_.lock();
  if (pending_.empty() && !retained_) {
    co_return true;
  }
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    base::logWarning("What windows hold is not kept, as the Policy service is unavailable: %ld.",
                     static_cast<long>(opened.status()));
    pending_.clear();
    retained_.reset();
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  transport.start();

  auto kept = true;
  auto note = [&kept](SystemCallError status) {
    if (status != SystemCallError::kSuccess && status != SystemCallError::kNotFound) {
      kept = false;
      base::logWarning("What a window holds was not kept: %ld.", static_cast<long>(status));
    }
  };
  if (auto retained = std::exchange(retained_, std::nullopt)) {
    auto request = policy.retainWindowsRequest();
    auto windows = request.initWindows(static_cast<unsigned>(retained->size()));
    for (unsigned index = 0; index < windows.size(); ++index) {
      windows[index].setApplication((*retained)[index].first.c_str());
      windows[index].setId((*retained)[index].second.c_str());
    }
    auto answer = co_await request.send();
    note(answer.status());
  }
  while (!pending_.empty()) {
    auto next = pending_.extract(pending_.begin());
    const auto &[application, id] = next.key();
    if (next.mapped()) {
      auto request = policy.keepWindowRequest();
      request.setApplication(application.c_str());
      window::write(*next.mapped(), request.initRestore());
      auto answer = co_await request.send();
      note(answer.status());
    } else {
      auto request = policy.forgetWindowRequest();
      request.setApplication(application.c_str());
      request.setId(id.c_str());
      auto answer = co_await request.send();
      note(answer.status());
    }
  }
  transport.stop();
  co_return kept;
}
} // namespace desktop::compositor
