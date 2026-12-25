/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Commands of the host's for programs in Linux
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "authority.h"
#include <base/channel.h>
#include <base/executor.h>
#include <deque>
#include <optional>
#include <stdint.h>
#include <vms.rpc.h>

namespace desktop::vms::manager {

// The commands of the host's that programs in a guest ask for with `desktop`, which one program on
// the host allowed and runs: it asks for each on a channel of its own. The service passes them on,
// and starts none itself. See services/vms.md#desktop-commands-in-linux.
class AllowedCommands final : public rpc::HostCommands::Service {
public:
  // Serves the program at the far end of `channel`, whose commands Linux asks for as `id`.
  AllowedCommands(base::Executor &executor, base::Channel channel, uint32_t id)
      : id(id), server_(executor, std::move(channel), *this) {
    server_.start();
  }

  base::rpc::Handled next(NextContext context) override;

  // Gives the program one command's session, for a guest that has `reach` now, where there is room
  // for it to wait.
  void give(base::Channel session, Reach reach);
  bool room() const { return queued_.size() < kMostQueued; }

  // Whether the program still takes them, and whether nothing refers to this any more.
  bool open() { return !server_.finished(); }

  // Ends them, which tells the program.
  void close() { server_.close(); }

  bool finished() { return server_.finished() && server_.idle(); }

  const uint32_t id;

private:
  // The most sessions that wait for the program to ask for them.
  static constexpr size_t kMostQueued = 32;

  struct Given {
    base::Channel session;
    Reach reach;
  };
  static void answer(NextContext &context, Given given);

  std::deque<Given> queued_;
  std::optional<NextContext> asking_;
  rpc::HostCommands::Server server_;
};
} // namespace desktop::vms::manager
