/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recent documents
 *   Desktop Open Library
 **********************************************************/
#include <base/registry.h>
#include <base/rpc/client.h>
#include <open.rpc.h>
#include <open/recent.h>
#include <utility>

namespace desktop::open {

base::Async<std::vector<RecentFile>> recentDocuments(base::Executor &executor) {
  std::vector<RecentFile> found;
  auto opened = co_await base::openService(executor, "open");
  if (!opened.ok()) {
    co_return found;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  transport.start();
  auto answer = co_await broker.recentRequest().send();
  transport.stop();
  if (answer.ok()) {
    for (auto file : answer.results().getFiles()) {
      found.push_back({file.getPath().cStr(), file.getWrite()});
    }
  }
  co_return found;
}

base::Async<bool> forgetRecent(base::Executor &executor, std::string path) {
  auto opened = co_await base::openService(executor, "open");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  transport.start();
  auto request = broker.forgetRecentRequest();
  request.setPath(path.c_str());
  auto answer = co_await request.send();
  transport.stop();
  co_return answer.ok();
}
} // namespace desktop::open
