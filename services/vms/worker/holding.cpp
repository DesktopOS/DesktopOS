/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keeping the display on
 *   Desktop VM Manager
 **********************************************************/
#include "holding.h"
#include <base/registry.h>
#include <base/rpc/client.h>
#include <power.rpc.h>

namespace desktop::vms::worker {

base::Async<base::Event> holdDisplay(base::Executor &executor, const char *reason) {
  auto opened = co_await base::openService(executor, "power.hold");
  if (!opened.ok()) {
    co_return base::Event();
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::PowerHold::kInterfaceId);
  transport.start();
  rpc::PowerHold::Client power(transport);
  auto request = power.holdRequest();
  request.setKind(::HoldKind::DISPLAY);
  request.setReason(reason);
  auto answer = co_await request.send();
  transport.stop();
  co_return answer.ok() ? answer.handles.hold.take() : base::Event();
}
} // namespace desktop::vms::worker
