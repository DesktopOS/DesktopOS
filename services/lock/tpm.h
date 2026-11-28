/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lock
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "slots.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <chrono>
#include <device.rpc.h>
#include <memory>
#include <stdint.h>
#include <tpm.rpc.h>
#include <vector>

// The TPM's half of a password slot: a secret sealed by the machine's TPM under an auth value
// derived from the password, which only that TPM unseals, and only for that auth value, counting
// each wrong one against its dictionary-attack lockout. Lock builds the TPM 2.0 commands itself and
// drivers/tpm carries them.
//
// Everything sealed is under the TPM's storage root key, an ECC P-256 key with the TCG's standard
// template, made again from the owner hierarchy each time, so nothing is kept in the TPM. Its name
// is kept with what it sealed, and unsealing refuses a TPM whose key has another. The sealed object
// asks its auth value through an HMAC session salted with that key, whose parameters are encrypted
// with AES-128-CFB both ways, so neither the auth value nor the secret crosses the bus in the
// clear. See services/encryption-proposal.md#the-tpm.
namespace desktop::lock {

// The secret a TPM seals, the TPM's half of a password slot's key, and the auth value it is sealed
// under, at most the size of a SHA-256 digest.
constexpr size_t kTpmSecretSize = 32;
constexpr size_t kTpmAuthSize = 32;

// The most a sealed object takes as kept: the storage root key's name and the object's public and
// private areas, as the TPM marshals them. What a key area holds is checked against it.
constexpr size_t kMostSealed = 1024;

enum class Unsealed {
  kUnsealed,

  // The auth value is not the one the secret was sealed under: a wrong password, which the TPM
  // counts toward its lockout.
  kRefused,

  // The TPM is refusing every authorization it counts, until enough time has passed.
  kLockedOut,

  // The secret was sealed by another TPM, or by this one before it was cleared, whose storage root
  // key was not this one's. Only the recovery key opens what it protects.
  kOtherTpm,

  // The owner hierarchy has a password, without which no storage root key can be made.
  kOwnerPassword,

  // The TPM did not answer, or answered with something this does not take.
  kFailed,
};

// The TPM's dictionary-attack lockout, as TPM2_GetCapability reports it: the wrong authorizations
// it counts now, how many put it in lockout, and how many seconds each takes to be forgotten.
struct Lockout {
  uint32_t failures = 0;
  uint32_t most = 0;
  uint32_t interval = 0;
  bool locked = false;
};

class Tpm {
public:
  // The machine's TPM, through a connection of its own that holds it until this is destroyed. Waits
  // up to `wait` for a driver to bind one, asking the device registry four times a second. Null
  // without one, or if it could not be opened.
  static base::Async<std::unique_ptr<Tpm>> open(base::Executor &executor,
                                                std::chrono::nanoseconds wait);

  // Seals `secret`, kTpmSecretSize bytes, under `auth`, kTpmAuthSize bytes, giving what is kept to
  // unseal it, at most kMostSealed bytes. kRefused does not occur.
  base::Async<Unsealed> seal(const Secret &auth, const Secret &secret,
                             std::vector<uint8_t> &sealed);

  // The secret `sealed` holds, given the auth value it was sealed under. `sealed` comes from a
  // disk, so it is read as anything a disk holds is.
  base::Async<Unsealed> unseal(const std::vector<uint8_t> &sealed, const Secret &auth,
                               Secret &secret);

  // The dictionary-attack lockout as it stands. False if the TPM did not say.
  base::Async<bool> lockout(Lockout &into);

  // One command and its response, for the suite. kSuccess with the TPM's response, whatever its
  // code.
  base::Async<SystemCallError> submit(const std::vector<uint8_t> &command,
                                      std::vector<uint8_t> &response);

  Tpm(std::unique_ptr<base::rpc::Client> transport) : transport_(std::move(transport)) {
    client_ = std::make_unique<rpc::Tpm::Client>(*transport_);
  }
  ~Tpm();

private:
  struct Primary;
  struct Session;

  base::Async<Unsealed> createPrimary(Primary &into);
  base::Async<Unsealed> startSession(const Primary &primary, Session &into);
  base::Async<bool> flush(uint32_t handle);

  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Tpm::Client> client_;
};
} // namespace desktop::lock
