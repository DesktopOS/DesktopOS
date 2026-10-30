/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The ssh-agent protocol
 *   Desktop Key Agent
 **********************************************************/
#pragma once
#include "keeper.h"

#include <base/async.h>
#include <base/executor.h>
#include <span>
#include <string>

// The ssh-agent protocol (draft-ietf-sshm-ssh-agent), as OpenSSH's ssh, ssh-add and git speak it
// on /dev/ssh-agent. See services/keys.md#the-ssh-agent-protocol.
namespace desktop::keys {

// The longest message either side sends, OpenSSH's limit, past which a connection is closed.
inline constexpr size_t kLongestMessage = 256 * 1024;

class Agent {
public:
  Agent(base::Executor &executor, Keeper &keeper) : executor_(executor), keeper_(keeper) {}

  // The answer to one message, its type and contents without the length before them, from
  // `caller`.
  base::Async<Bytes> answer(const Caller &caller, std::span<const uint8_t> message);

private:
  Bytes identities(const Caller &caller);
  base::Async<Bytes> sign(const Caller &caller, Reader &reader);
  Bytes add(const Caller &caller, Reader &reader, bool constrained);
  Bytes remove(const Caller &caller, Reader &reader);
  Bytes removeAll(const Caller &caller);
  Bytes extension(Reader &reader);

  base::Executor &executor_;
  Keeper &keeper_;
};
} // namespace desktop::keys
