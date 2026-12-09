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
#include <span>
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

// A Wi-Fi network's pairwise master key, by the network's name: both bytes.
struct KeptWirelessKey {
  std::vector<uint8_t> ssid;
  std::vector<uint8_t> key;
  int64_t added = 0;

  bool operator==(const KeptWirelessKey &) const = default;
};

// The longest network name and the size of a key, as IEEE 802.11 has them.
inline constexpr size_t kLongestSsid = 32;
inline constexpr size_t kWirelessKeyBytes = 32;

// A Bluetooth bond, by its controller's address and its peer's identity address, as the bluetooth
// service gives them: what it holds is the service's, and the agent keeps it unread.
struct KeptBluetoothBond {
  std::vector<uint8_t> controller;
  std::vector<uint8_t> peer;
  std::vector<uint8_t> bond;
  int64_t added = 0;

  bool same(const std::vector<uint8_t> &otherController,
            const std::vector<uint8_t> &otherPeer) const {
    return (controller == otherController) && (peer == otherPeer);
  }
  bool operator==(const KeptBluetoothBond &) const = default;
};

// A controller's address, a peer's type and address, and the most a bond may hold.
inline constexpr size_t kBluetoothControllerBytes = 6;
inline constexpr size_t kBluetoothPeerBytes = 7;
inline constexpr size_t kLongestBluetoothBond = 1024;

// A secret the agent made for an application, by the application as the Loader names it and the
// name it asked for, which checkName allows. See Keys.secret in keys.capnp.
struct KeptSecret {
  std::string application;
  std::string name;
  std::vector<uint8_t> secret;
  int64_t added = 0;

  // Whether this is the secret `application` asked for as `name`: its application and name the
  // same, ignoring case, as the file names that hold the application are compared.
  bool same(std::string_view application, std::string_view name) const;

  bool operator==(const KeptSecret &) const = default;
};

// The size of a secret: a key for AES-256.
inline constexpr size_t kSecretBytes = 32;

// What an application's key does: Ed25519 signs, and X25519 agrees.
enum class ApplicationKeyType : uint8_t { kEd25519, kX25519 };

// A key pair the agent made for an application, by the application as the Loader names it and the
// public half. The label, which checkName allows, only describes it. See Keys.makeApplicationKey in
// keys.capnp.
struct KeptApplicationKey {
  std::string application;
  ApplicationKeyType type = ApplicationKeyType::kEd25519;
  std::string label;
  std::vector<uint8_t> key;
  std::vector<uint8_t> secret;
  int64_t added = 0;

  // Whether this is `application`'s key with the public half `key`, the application compared as a
  // KeptSecret's is.
  bool same(std::string_view application, std::span<const uint8_t> key) const;

  bool operator==(const KeptApplicationKey &) const = default;
};

// The size of each half of either type, and the most keys one application has, which is far more
// than any needs: one that loses track of its keys stops being given more.
inline constexpr size_t kApplicationKeyBytes = 32;
inline constexpr size_t kMostApplicationKeys = 64;

// Whether two names of applications, as the Loader gives them, are the same one: a system program's
// catalog name, or any other's path, whose parts are compared as file names are.
bool sameApplication(std::string_view first, std::string_view second);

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

  const std::vector<KeptWirelessKey> &wirelessKeys() const { return wireless_; }

  // Keeps a network's key, replacing the one for its name. False for a name of none or more than
  // kLongestSsid bytes, or a key not of kWirelessKeyBytes.
  bool keepWirelessKey(KeptWirelessKey key);

  // Forgets a network's key. False if none is kept.
  bool forgetWirelessKey(const std::vector<uint8_t> &ssid);

  const std::vector<KeptBluetoothBond> &bluetoothBonds() const { return bluetooth_; }

  // Keeps a bond, replacing the one for the same controller and peer. False for a controller not of
  // kBluetoothControllerBytes, a peer not of kBluetoothPeerBytes, or a bond of none or more than
  // kLongestBluetoothBond bytes.
  bool keepBluetoothBond(KeptBluetoothBond bond);

  // Forgets a bond. False if none is kept.
  bool forgetBluetoothBond(const std::vector<uint8_t> &controller,
                           const std::vector<uint8_t> &peer);

  const std::vector<KeptSecret> &secrets() const { return secrets_; }

  // The secret kept for `application` as `name`, or null.
  const KeptSecret *findSecret(std::string_view application, std::string_view name) const;

  // Keeps a secret, replacing the one for the same application and name. False for an empty
  // application, a name checkName refuses or a secret not of kSecretBytes.
  bool keepSecret(KeptSecret secret);

  // Forgets the secret for `application` and `name`. False if none is kept.
  bool forgetSecret(std::string_view application, std::string_view name);

  const std::vector<KeptApplicationKey> &applicationKeys() const { return applicationKeys_; }

  // `application`'s key with the public half `key`, or null.
  const KeptApplicationKey *findApplicationKey(std::string_view application,
                                               std::span<const uint8_t> key) const;

  // Keeps a key, replacing the application's with the same public half. False for an empty
  // application, a label checkName refuses, a half not of kApplicationKeyBytes, or an application
  // that has kMostApplicationKeys others.
  bool keepApplicationKey(KeptApplicationKey key);

  // Forgets `application`'s key with the public half `key`. False if none is kept.
  bool forgetApplicationKey(std::string_view application, std::span<const uint8_t> key);

private:
  std::vector<KeptKey> keys_;
  std::vector<KeptPassword> passwords_;
  std::vector<KeptWirelessKey> wireless_;
  std::vector<KeptBluetoothBond> bluetooth_;
  std::vector<KeptSecret> secrets_;
  std::vector<KeptApplicationKey> applicationKeys_;
};
} // namespace desktop::keys
