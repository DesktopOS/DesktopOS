/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Commands of the host's for programs in Linux
 *   Desktop VM Manager
 **********************************************************/
#include "commands.h"
#include <utility>

namespace desktop::vms::manager {

base::rpc::Handled AllowedCommands::next(NextContext context) {
  if (!queued_.empty()) {
    auto given = std::move(queued_.front());
    queued_.pop_front();
    answer(context, std::move(given));
    co_return;
  }
  asking_.emplace(std::move(context));
  co_return;
}

void AllowedCommands::give(base::Channel session, Reach reach) {
  if (asking_) {
    answer(*asking_, {std::move(session), std::move(reach)});
    asking_.reset();
  } else {
    queued_.push_back({std::move(session), std::move(reach)});
  }
}

void AllowedCommands::answer(NextContext &context, Given given) {
  auto results = context.results();
  context.handles.session = std::move(given.session);
  results.setGuest(given.reach.guest.c_str());
  auto folders = results.initFolders(static_cast<unsigned>(given.reach.folders.size()));
  for (unsigned index = 0; index < folders.size(); ++index) {
    folders[index].setPath(given.reach.folders[index].first.c_str());
    folders[index].setWrite(given.reach.folders[index].second);
  }
  results.setLocal(given.reach.local);
  results.setInternet(given.reach.internet);
  auto hosts = results.initHosts(static_cast<unsigned>(given.reach.hosts.size()));
  for (unsigned index = 0; index < hosts.size(); ++index) {
    hosts.set(index, given.reach.hosts[index].c_str());
  }
  context.reply();
}
} // namespace desktop::vms::manager
