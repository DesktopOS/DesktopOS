/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging on with the key agent
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <keys.rpc.h>
#include <smb/client.h>
#include <string>

// Answers a server's challenge with Keys.ntlm, so the password stays with the key agent. The caller
// needs `keys:ntlm` (or `keys:password`) for the host; see services/keys.md#ntlm.
namespace desktop::smb {

class AgentLogin final : public Authenticator {
public:
  // `host` and `user` name the login as Location::loginHost and loginUser give them. An empty user
  // takes the first login kept for the host.
  AgentLogin(rpc::Keys::Client &keys, std::string host, std::string user)
      : keys_(keys), host_(std::move(host)), user_(std::move(user)) {}

  // kNoPassword when the agent keeps no login for the host and user, kAccessDenied when the caller
  // may not use it.
  base::Async<Status> answer(const ntlm::Challenge &challenge, Login &into) override;

private:
  rpc::Keys::Client &keys_;
  std::string host_;
  std::string user_;
};
} // namespace desktop::smb
