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
#include <base/waiters.h>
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

  // Whether it is an application of its own, which secrets are kept for (Provider.connect's
  // `kept`).
  bool kept = false;

  // Whether it belongs to a remote session, for which nobody at the computer is asked.
  bool remote = false;

  // keys:manage: adding, making, removing and renaming keys.
  bool mayManage() const;

  // keys:ssh, or keys:ssh/<name> for this key.
  bool maySign(std::string_view name) const;

  // keys:password, or keys:password/<host> for this host without its port.
  bool mayUsePassword(std::string_view host) const;

  // keys:ntlm, or keys:ntlm/<host>: NTLMv2 answers computed with a password, which whoever may be
  // given the password may have too.
  bool mayUseNtlm(std::string_view host) const;

  // keys:ntlm, or keys:ntlm/<host>, itself: keeping and replacing an SMB login's password, which
  // the caller may log on with but never read. See services/keys.md#ntlm.
  bool mayKeepNtlm(std::string_view host) const;

  // keys:wireless: the Wi-Fi networks' keys, which only the wireless service is given.
  bool mayUseWireless() const;

  // keys:bluetooth: the Bluetooth bonds, which only the bluetooth service is given.
  bool mayUseBluetooth() const;

  // keys:secret, or keys:secret/<name> for this name.
  bool mayHaveSecret(std::string_view name) const;

  // keys:own: having key pairs of its own made, and using them.
  bool mayHaveKeys() const;
};

// Whether the person lets `caller` use the key or password the agent identifies as `key` and calls
// `name`, as the Policy service answers, asking them on the trusted path unless an answer it kept
// says already; kAccessDenied if not, and kRemote if the caller is in a remote session and they
// would be asked. Asked for a confined caller, and for every use of a key to be confirmed
// (`every`). See services/policy.md#keys.
base::Async<SystemCallError> consent(base::Executor &executor, const Caller &caller,
                                     std::string key, std::string name, bool every);

// The SSH keys, passwords, Wi-Fi keys, Bluetooth bonds, secrets and applications' keys, read from
// the store when the service starts and written back whenever they change. This service alone
// writes the store; one changed by anything else while it runs is not read again until it restarts.
// A store that is not there is read again at each use until one is written, since the service can
// start, for the wireless service at boot, before the user volume that holds it is mounted.
//
// Once the Lock service gives the key the store is encrypted under (unlock()), it is written
// encrypted. One read encrypted before then is locked: nothing is held or written until it is
// given. See services/keys.md#the-store.
class Keeper {
public:
  struct Held {
    KeptKey record;
    std::unique_ptr<SshKey> key;
  };

  explicit Keeper(base::Executor &executor) : unlocked_(executor) {}

  void load();

  // Whether the store read is encrypted and the key it is under has not been given, and waiting
  // until it has.
  bool locked() const { return locked_; }

  // Reads the store if it has not been, and waits until it is not locked: at once for one in the
  // clear, one opened, and none.
  base::Async<bool> opened() {
    ensureLoaded();
    while (locked_) {
      co_await unlocked_;
    }
    co_return true;
  }

  // The key the store is encrypted under, from the Lock service: a store read encrypted is read
  // again with it, and from now on the store is written encrypted.
  void unlock(Bytes key);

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

  // Passwords and Wi-Fi keys, as Store keeps them, written back whenever they change. A password
  // kept for the session is held here alone and never written, and answers for its login before a
  // kept one does; keeping one for the store forgets the session's for the same login.
  const KeptPassword *password(const KeptPassword &request) {
    ensureLoaded();
    if (const auto *found = session_.findPassword(request)) {
      return found;
    }
    return others_.findPassword(request);
  }
  const std::vector<KeptPassword> &passwords() {
    ensureLoaded();
    return others_.passwords();
  }
  const std::vector<KeptPassword> &sessionPasswords() const { return session_.passwords(); }
  bool keepPassword(KeptPassword password, bool session = false);

  // Forgets the login's password, both the session's and the store's; false if neither is kept.
  bool forgetPassword(const KeptPassword &login);
  const std::vector<KeptWirelessKey> &wirelessKeys() {
    ensureLoaded();
    return others_.wirelessKeys();
  }
  bool keepWirelessKey(KeptWirelessKey key);
  bool forgetWirelessKey(const std::vector<uint8_t> &ssid);
  const std::vector<KeptBluetoothBond> &bluetoothBonds() {
    ensureLoaded();
    return others_.bluetoothBonds();
  }
  bool keepBluetoothBond(KeptBluetoothBond bond);
  bool forgetBluetoothBond(const std::vector<uint8_t> &controller,
                           const std::vector<uint8_t> &peer);

  // The secret kept for `application` as `name`, made and kept if there is none, or why not:
  // kInvalid for a name checkName refuses, kUnexpected if a new one could not be written to the
  // store, which leaves it unmade, since what was encrypted with a secret the store lost could not
  // be read again.
  SystemCallError secret(std::string_view application, std::string_view name,
                         const KeptSecret *&found);
  const std::vector<KeptSecret> &secrets() {
    ensureLoaded();
    return others_.secrets();
  }
  bool forgetSecret(std::string_view application, std::string_view name);

  // A new key for `application`, or why not: kInvalid for a label checkName refuses, kOutOfBounds
  // if it has kMostApplicationKeys, kUnexpected if it could not be made or written to the store,
  // which leaves it unmade.
  SystemCallError makeApplicationKey(std::string_view application, ApplicationKeyType type,
                                     std::string_view label, const KeptApplicationKey *&made);
  const KeptApplicationKey *applicationKey(std::string_view application,
                                           std::span<const uint8_t> key) {
    ensureLoaded();
    return others_.findApplicationKey(application, key);
  }
  const std::vector<KeptApplicationKey> &applicationKeys() {
    ensureLoaded();
    return others_.applicationKeys();
  }
  bool forgetApplicationKey(std::string_view application, std::span<const uint8_t> key);

private:
  void ensureLoaded() {
    if (!loaded_) {
      load();
    }
  }

  // Writes the keys to the store, logging why not if it cannot, and answering whether it did.
  bool save();

  std::vector<Held> held_;

  // Everything but the SSH keys, in a store of its own, whose SSH keys are unused.
  Store others_;

  // The passwords kept for the session alone, in a store never written; only its passwords are
  // used.
  Store session_;

  // Whether the store was read, or found unreadable, or written: anything but not there.
  bool loaded_ = false;

  // The key from the Lock service, and the store's own random key, which is wrapped under it in the
  // store, so the store is written again under the same key; both empty until unlock().
  Bytes storeKey_;
  Bytes ownKey_;
  bool locked_ = false;
  base::Waiters unlocked_;
};
} // namespace desktop::keys
