/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Whether desktopfs's background scrub may run
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <base/registry.h>
#include <power.rpc.h>

// The one part of the format that asks another service, kept out of scrub.cpp so the rest builds
// for the build machine as it is: crashpoints.cpp answers it there.
namespace desktop::filesystem {

base::Async<bool> DesktopFormat::onMains(Reader &reader) {
  // A machine with no power service, or none that answers, is taken to have no battery.
  auto opened = co_await base::openService(reader.executor(), "power.status");
  if (!opened.ok()) {
    co_return true;
  }

  base::rpc::Client transport(reader.executor(), opened.handles.service.take(),
                              rpc::PowerStatus::kInterfaceId);
  rpc::PowerStatus::Client power(transport);
  transport.start();
  auto status = co_await power.statusRequest().send();
  transport.close();

  // On its battery is with an adapter present that reports itself offline, as services/power.md
  // has it for the screen's timeouts.
  co_return !status.ok() || !status.results().getAcPresent() || status.results().getAcOnline();
}
} // namespace desktop::filesystem
