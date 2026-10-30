/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The keys the agent holds
 *   Desktop Key Agent
 **********************************************************/
#pragma once
#include "sshkey.h"
#include "store.h"

#include <base/async.h>
#include <base/error.h>
#include <base/executor.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::keys {

// Who is asking, as the Loader named them with their connection (Provider.connect), and what their
// scopes let them do. See services/keys.md#scopes.
struct Caller {
  std::string application;
  std::string sandbox;
  std::vector<std::string> scopes;

  // keys:manage: adding, making, removing and renaming keys.
  bool mayManage() const;

  // keys:ssh, or keys:ssh/<name> for this key.
  bool maySign(std::string_view name) const;

  // keys:password, or keys:password/<host> for this host without its port.
  bool mayUsePassword(std::string_view host) const;
};

// Whether the person lets `caller` use the key or password the agent identifies as `key` and calls
// `name`, as the Policy service answers, asking them on the trusted path unless an answer it kept
// says already; false if they cannot be asked. Asked for a confined caller, and for every use of a
// key to be confirmed (`every`). See services/policy.md#keys.
base::Async<bool> consent(base::Executor &executor, const Caller &caller, std::string key,
                          std::string name, bool every);

// The SSH keys and passwords, read from the store when the service starts and written back whenever
// they change.
// This service alone writes the store; one changed by anything else while it runs is not read
// again until it restarts.
class Keeper {
public:
  struct Held {
    KeptKey record;
    std::unique_ptr<SshKey> key;
  };

  void load();

  // Every key, in name order, with those that have expired forgotten first.
  const std::vector<Held> &keys();
  const Held *named(std::string_view name);
  const Held *withBlob(std::span<const uint8_t> blob);

  // Keeps a key the ssh-agent protocol added, named from its comment (nameFor in store.h), and
  // answers it; a key already held keeps its name and takes the new constraints. `lifetime` is in
  // seconds, zero for none.
  const Held *add(std::unique_ptr<SshKey> key, std::string_view comment, uint32_t lifetime,
                  bool confirm);

  // A new key named `name`, or why not: kInvalid for a name checkName refuses or bits out of range,
  // kExists for a name in use.
  SystemCallError generate(std::string_view name, KeyType type, uint32_t bits, const Held *&made);

  bool remove(std::string_view name);
  bool removeAll();

  // kNotFound, kInvalid or kExists as Keys.rename describes.
  SystemCallError rename(std::string_view name, std::string_view to);

  // Passwords, as Store keeps them, written back whenever they change.
  const KeptPassword *password(const KeptPassword &request) const {
    return logins_.findPassword(request);
  }
  const std::vector<KeptPassword> &passwords() const { return logins_.passwords(); }
  bool keepPassword(KeptPassword password);
  bool forgetPassword(const KeptPassword &login);

private:
  // Writes the keys to the store, logging why not if it cannot.
  void save();

  std::vector<Held> held_;

  // The passwords, in a store of their own; its keys are unused.
  Store logins_;
};
} // namespace desktop::keys
