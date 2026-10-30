/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The ssh-agent protocol
 *   Desktop Key Agent
 **********************************************************/
#include "agent.h"

#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <policy.rpc.h>
#include <service_registry.rpc.h>

namespace desktop::keys {
namespace {

// Message numbers.
constexpr uint8_t kFailure = 5;
constexpr uint8_t kSuccess = 6;
constexpr uint8_t kRequestIdentities = 11;
constexpr uint8_t kIdentitiesAnswer = 12;
constexpr uint8_t kSignRequest = 13;
constexpr uint8_t kSignResponse = 14;
constexpr uint8_t kAddIdentity = 17;
constexpr uint8_t kRemoveIdentity = 18;
constexpr uint8_t kRemoveAllIdentities = 19;
constexpr uint8_t kAddConstrainedIdentity = 25;
constexpr uint8_t kExtension = 27;
constexpr uint8_t kExtensionResponse = 29;

// Constraints on an added key.
constexpr uint8_t kLifetime = 1;
constexpr uint8_t kConfirm = 2;

// The one extension answered, which names the extensions answered, and so only itself.
constexpr std::string_view kQuery = "query";

Bytes reply(uint8_t type) { return {type}; }
} // namespace

base::Async<Bytes> Agent::answer(const Caller &caller, std::span<const uint8_t> message) {
  Reader reader(message);
  uint8_t type = 0;
  if (!reader.byte(type)) {
    co_return reply(kFailure);
  }
  switch (type) {
  case kRequestIdentities:
    co_return identities(caller);
  case kSignRequest:
    co_return co_await sign(caller, reader);
  case kAddIdentity:
  case kAddConstrainedIdentity:
    co_return add(caller, reader, type == kAddConstrainedIdentity);
  case kRemoveIdentity:
    co_return remove(caller, reader);
  case kRemoveAllIdentities:
    co_return removeAll(caller);
  case kExtension:
    co_return extension(reader);
  default:
    // Locking, smart cards and the SSH 1 messages, none of which this agent does.
    co_return reply(kFailure);
  }
}

// The keys the caller may sign with, named as scopes name them.
Bytes Agent::identities(const Caller &caller) {
  std::vector<const Keeper::Held *> usable;
  for (const auto &held : keeper_.keys()) {
    if (caller.maySign(held.record.name)) {
      usable.push_back(&held);
    }
  }
  Writer out;
  out.byte(kIdentitiesAnswer);
  out.u32(static_cast<uint32_t>(usable.size()));
  for (const auto *held : usable) {
    out.string(held->key->publicBlob());
    out.text(held->record.name);
  }
  return std::move(out.bytes);
}

base::Async<Bytes> Agent::sign(const Caller &caller, Reader &reader) {
  std::span<const uint8_t> blob, data;
  uint32_t flags = 0;
  if (!reader.string(blob) || !reader.string(data) || !reader.u32(flags) || !reader.done()) {
    co_return reply(kFailure);
  }
  const auto *held = keeper_.withBlob(blob);
  if (!held || !caller.maySign(held->record.name)) {
    // The same answer for a key not held as for one held but not the caller's, so nothing learns
    // which keys exist beyond its own.
    base::logInfo("%s asked to sign with a key it may not use.", caller.application.c_str());
    co_return reply(kFailure);
  }

  // A confined program's first use of a key, and every use of a key added to be confirmed, waits
  // for the person's answer. The keys may change meanwhile, so the key is found again after.
  if (!caller.sandbox.empty() || held->record.confirm) {
    auto name = held->record.name;
    if (!co_await consent(caller, "ssh:" + held->key->fingerprint(), name, held->record.confirm)) {
      base::logInfo("%s was not allowed to sign with %s.", caller.application.c_str(),
                    name.c_str());
      co_return reply(kFailure);
    }
    held = keeper_.withBlob(blob);
    if (!held || !caller.maySign(held->record.name)) {
      co_return reply(kFailure);
    }
  }

  auto signature = held->key->sign(data, flags);
  if (signature.empty()) {
    base::logWarning("The key %s could not sign.", held->record.name.c_str());
    co_return reply(kFailure);
  }
  base::logDebug("%s signed with %s.", caller.application.c_str(), held->record.name.c_str());
  Writer out;
  out.byte(kSignResponse);
  out.string(signature);
  co_return std::move(out.bytes);
}

base::Async<bool> Agent::consent(const Caller &caller, std::string key, std::string name,
                                 bool every) {
  auto opened = co_await base::openService(executor_, "policy");
  if (!opened.ok()) {
    base::logWarning("The Policy service could not be reached to ask about %s: %ld.", name.c_str(),
                     static_cast<long>(opened.status()));
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  transport.start();
  auto request = policy.useKeyRequest();
  request.setSandbox(caller.sandbox.c_str());
  request.setApplication(caller.application.c_str());
  request.setKey(key.c_str());
  request.setName(name.c_str());
  request.setEvery(every);
  auto answered = co_await request.send();
  transport.stop();
  if (!answered.ok()) {
    base::logInfo("The person could not be asked about %s: %ld.", name.c_str(),
                  static_cast<long>(answered.status()));
    co_return false;
  }
  co_return answered.results().getAllowed();
}

Bytes Agent::add(const Caller &caller, Reader &reader, bool constrained) {
  if (!caller.mayManage()) {
    base::logInfo("%s asked to add a key without keys:manage.", caller.application.c_str());
    return reply(kFailure);
  }
  std::string error;
  auto key = SshKey::read(reader, error);
  std::string_view comment;
  if (!key || !reader.text(comment)) {
    base::logInfo("A key %s added was refused: %s.", caller.application.c_str(),
                  key ? "it has no comment" : error.c_str());
    return reply(kFailure);
  }

  uint32_t lifetime = 0;
  auto confirm = false;
  while (constrained && !reader.done()) {
    uint8_t constraint = 0;
    reader.byte(constraint);
    if ((constraint == kLifetime) && reader.u32(lifetime)) {
      continue;
    }
    if (constraint == kConfirm) {
      confirm = true;
      continue;
    }
    // Extensions, such as OpenSSH's destination constraints, would limit the key in ways this
    // agent does not keep to, so a key asking for one is refused rather than held without it.
    base::logInfo("A key %s added was refused: it asks for a constraint (%u) this agent does not "
                  "keep.",
                  caller.application.c_str(), constraint);
    return reply(kFailure);
  }
  if (!reader.done()) {
    return reply(kFailure);
  }

  const auto *held = keeper_.add(std::move(key), comment, lifetime, confirm);
  if (!held) {
    return reply(kFailure);
  }
  base::logInfo("%s added the key %s.", caller.application.c_str(), held->record.name.c_str());
  return reply(kSuccess);
}

Bytes Agent::remove(const Caller &caller, Reader &reader) {
  std::span<const uint8_t> blob;
  if (!caller.mayManage() || !reader.string(blob) || !reader.done()) {
    return reply(kFailure);
  }
  const auto *held = keeper_.withBlob(blob);
  if (!held) {
    return reply(kFailure);
  }
  auto name = held->record.name;
  keeper_.remove(name);
  base::logInfo("%s removed the key %s.", caller.application.c_str(), name.c_str());
  return reply(kSuccess);
}

Bytes Agent::removeAll(const Caller &caller) {
  if (!caller.mayManage()) {
    return reply(kFailure);
  }
  if (keeper_.removeAll()) {
    base::logInfo("%s removed every key.", caller.application.c_str());
  }
  return reply(kSuccess);
}

Bytes Agent::extension(Reader &reader) {
  std::string_view name;
  if (!reader.text(name) || (name != kQuery)) {
    // OpenSSH's session-bind@openssh.com among them, which only destination constraints use.
    return reply(kFailure);
  }
  Writer out;
  out.byte(kExtensionResponse);
  out.text(kQuery);
  return std::move(out.bytes);
}
} // namespace desktop::keys
