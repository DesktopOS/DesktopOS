/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the key agent keeps
 *   Desktop Key Agent
 **********************************************************/
#pragma once
#include <cstdint>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

// The keys the agent keeps, as they are written in its store, which no file view shows (see
// services/keys.md#the-store). Only the records: the agent reads each key's private parts with
// sshkey.h. Separate from the service so that the build machine can test it.
namespace desktop::keys {

// One SSH key: its name, which scopes name it by, and its private parts as SshKey::secret() makes
// them, in base64.
struct KeptKey {
  std::string name;
  std::string secret;

  // When it was added, and when it is forgotten, in seconds since the epoch; zero for never.
  int64_t added = 0;
  int64_t expires = 0;

  // Whether each use asks the person first (ssh-add -c).
  bool confirm = false;

  bool operator==(const KeptKey &) const = default;
};

// Whether `name` may name a key: 1 to 64 letters, digits and `.`, `_`, `-`, `+` and `@`, not
// starting with `.` or `-`, so it can be written in a scope (keys:ssh/<name>) and on a command
// line.
bool checkName(std::string_view name);

// A password and the login it is for, as Git's credential helper protocol describes one: see
// Keys.password in keys.capnp.
struct KeptPassword {
  std::string protocol;
  std::string host;
  std::string path;
  std::string username;
  std::string password;
  int64_t added = 0;

  // Whether this is the login `other` describes, password aside.
  bool same(const KeptPassword &other) const;

  bool operator==(const KeptPassword &) const = default;
};

// A login's host without its port, as a scope names it (keys:password/<host>).
std::string_view hostName(std::string_view host);

// Whether a login's fields can be kept: a protocol, a host and a user name, none holding a line
// break or a NUL, which Git's protocol could not carry, and a host without a slash.
bool checkLogin(const KeptPassword &login);

// A name for a key added by the ssh-agent protocol, from the comment it came with: the comment if
// it is a name, or else its last path component with anything a name may not hold replaced, and
// `key` if that leaves nothing; then made unique against `taken` by adding -2, -3 and so on.
std::string nameFor(std::string_view comment, const std::vector<std::string> &taken);

class Store {
public:
  // Reads the store's JSON. False if it is not a store at all; records that are malformed or repeat
  // a name are skipped.
  bool load(const settings::Value &value);
  settings::Value save() const;

  const std::vector<KeptKey> &keys() const { return keys_; }
  std::vector<std::string> names() const;
  const KeptKey *find(std::string_view name) const;

  // Adds a key, or replaces the one with the same name. False for a name checkName refuses.
  bool keep(KeptKey key);

  bool remove(std::string_view name);

  // False if `name` is not kept, `to` is not a name, or `to` names another key.
  bool rename(std::string_view name, std::string_view to);

  // Forgets every key that expired by `now`, answering whether any did.
  bool expire(int64_t now);

  const std::vector<KeptPassword> &passwords() const { return passwords_; }

  // The password for the login a request describes, as Keys.password chooses it: the same protocol
  // and host, ignoring case, the same path or none, preferring the same, and the same user name if
  // one is asked for. Null if none is kept.
  const KeptPassword *findPassword(const KeptPassword &request) const;

  // Keeps a password, replacing the one for the same login. False if checkLogin refuses it or the
  // password is empty.
  bool keepPassword(KeptPassword password);

  // Forgets the password for exactly this login. False if none is kept.
  bool forgetPassword(const KeptPassword &login);

private:
  std::vector<KeptKey> keys_;
  std::vector<KeptPassword> passwords_;
};
} // namespace desktop::keys
