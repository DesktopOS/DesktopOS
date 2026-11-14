/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging on with the key agent
 *   Desktop SMB Client
 **********************************************************/
#include <smb/agent.h>

namespace desktop::smb {

base::Async<Status> AgentLogin::answer(const ntlm::Challenge &challenge, Login &into) {
  auto request = keys_.ntlmRequest();
  request.setHost(host_.c_str());
  request.setUsername(user_.c_str());
  request.setServerChallenge(capnp::Data::Reader(challenge.serverChallenge, 8));
  request.setTargetInfo(
      capnp::Data::Reader(challenge.targetInfo.data(), challenge.targetInfo.size()));
  auto answered = co_await request.send();
  if (!answered.ok()) {
    switch (answered.status()) {
    case SystemCallError::kNotFound:
      co_return kNoPassword;
    case SystemCallError::kAccessDenied:
      co_return kAccessDenied;
    default:
      co_return kLogonFailure;
    }
  }
  auto results = answered.results();
  into.user = results.getUsername().cStr();
  into.domain = results.getDomain().cStr();
  auto bytes = [](capnp::Data::Reader data) { return Bytes(data.begin(), data.end()); };
  into.ntResponse = bytes(results.getNtResponse());
  into.lmResponse = bytes(results.getLmResponse());
  into.sessionKey = bytes(results.getSessionKey());
  co_return kSuccess;
}
} // namespace desktop::smb
