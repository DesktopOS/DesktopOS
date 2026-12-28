/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Who may log in from another computer
 *   Desktop Policy Service
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <settings/value.h>
#include <string>
#include <string_view>
#include <vector>

// Whether other computers may log in to this one with SSH, from where, and with which keys. Kept
// apart from reading and writing the file it is saved in and from the sheets, so the rules are
// tested on the build machine. See services/policy.md#remote-login.
namespace desktop::policy {

struct RemoteKey {
  // The public key as ssh::PublicKey::text writes it, its type and its base64, which names it.
  std::string key;

  // What the person calls it, usually the computer it is on.
  std::string name;

  // The sandbox profile what logs in with it runs under (library/loader.md#sandbox-profiles).
  std::string profile;

  // Whether `run` may start a program as itself (services/ssh.md#run).
  bool run = false;

  // When it was added and last logged in, in seconds since 1970, and the address it last logged in
  // from; zero and empty if it never has.
  int64_t added = 0;
  int64_t used = 0;
  std::string from;

  bool operator==(const RemoteKey &) const = default;
};

class RemoteLogin {
public:
  // The most keys kept, and the longest name of one, in bytes.
  static constexpr size_t kMostKeys = 64;
  static constexpr size_t kLongestName = 64;

  // Replaces what is held with `value`, as save() writes it, leaving out any key that is malformed
  // or there twice. False, holding what a new computer does, if `value` is not that shape at all.
  bool load(const settings::Value &value);
  settings::Value save() const;

  // Whether it is on, which it is not to start with, and whether only VPNs may reach it.
  bool enabled = false;
  bool tunnels = false;

  const std::vector<RemoteKey> &keys() const { return keys_; }
  const RemoteKey *find(std::string_view key) const;

  // Whether `name` can be a key's: printable text of at most kLongestName bytes, and some.
  static bool usableName(std::string_view name);

  // Keeps `key`, in place of the one with the same public key if there is one, which passes on when
  // it was added and last used. False, keeping nothing, for an unusable name or profile, or past
  // kMostKeys.
  bool keep(RemoteKey key);
  bool remove(std::string_view key);

  // Notes that `key` logged in at `now` from `address`. False if it is not kept.
  bool used(std::string_view key, std::string address, int64_t now);

  // Whether keeping `key` gives more than what is kept now, so the person is asked at the trusted
  // path: a key not kept, `run` where it was not allowed, or another profile, unless the one before
  // was `everything`, the profile that gives all there is.
  bool widens(const RemoteKey &key, std::string_view everything) const;

private:
  std::vector<RemoteKey> keys_;
};
} // namespace desktop::policy
