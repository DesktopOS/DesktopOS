/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test suite
 *   Desktop Core Program
 **********************************************************/
#include "../../services/lock/tpm.h"

#include <algorithm>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <optional>
#include <string>
#include <tpm.capnp.h>
#include <tpm.rpc.h>
#include <vector>

// The TPM through drivers/tpm, and Lock's sealing through it, when the run gave the machine one:
// tools/run.py --tpm, which says tpmtest=required, with a TPM that starts empty. See
// drivers/tpm.md.
namespace desktop::tpm_test {
namespace {
using namespace std::chrono_literals;
namespace lock = desktop::lock;

void put16(std::vector<uint8_t> &into, uint16_t value) {
  into.push_back(static_cast<uint8_t>(value >> 8));
  into.push_back(static_cast<uint8_t>(value));
}

void put32(std::vector<uint8_t> &into, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    into.push_back(static_cast<uint8_t>(value >> shift));
  }
}

uint32_t get32(const uint8_t *at) {
  return (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) |
         (static_cast<uint32_t>(at[2]) << 8) | at[3];
}

// A command: tag, size, code, then `body`, with the size filled in.
std::vector<uint8_t> command(uint16_t tag, uint32_t code, const std::vector<uint8_t> &body) {
  std::vector<uint8_t> built;
  put16(built, tag);
  put32(built, static_cast<uint32_t>(10 + body.size()));
  put32(built, code);
  built.insert(built.end(), body.begin(), body.end());
  return built;
}

uint32_t responseCode(const std::vector<uint8_t> &response) {
  return (response.size() >= 10) ? get32(response.data() + 6) : ~0u;
}

// TPM2_GetRandom for `count` bytes.
std::vector<uint8_t> getRandom(uint16_t count) {
  std::vector<uint8_t> body;
  put16(body, count);
  return command(0x8001, 0x17b, body);
}

// TPM2_GetCapability for the loaded transient objects' handles.
std::vector<uint8_t> transientHandles() {
  std::vector<uint8_t> body;
  put32(body, 1);
  put32(body, 0x80000000);
  put32(body, 16);
  return command(0x8001, 0x17a, body);
}

// TPM2_CreatePrimary under the owner hierarchy with an empty password, of an ECC P-256 storage key,
// which leaves a transient object loaded.
std::vector<uint8_t> createPrimary() {
  std::vector<uint8_t> body;
  put32(body, 0x40000001);
  put32(body, 9);
  put32(body, 0x40000009);
  put16(body, 0);
  body.push_back(0);
  put16(body, 0);
  put16(body, 4);
  put32(body, 0);
  std::vector<uint8_t> area;
  put16(area, 0x0023);
  put16(area, 0x000b);
  put32(area, 0x00030472);
  put16(area, 0);
  put16(area, 0x0006);
  put16(area, 128);
  put16(area, 0x0043);
  put16(area, 0x0010);
  put16(area, 0x0003);
  put16(area, 0x0010);
  put32(area, 0);
  put16(body, static_cast<uint16_t>(area.size()));
  body.insert(body.end(), area.begin(), area.end());
  put16(body, 0);
  put32(body, 0);
  return command(0x8002, 0x131, body);
}

struct Connection {
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Tpm::Client> tpm;
};

struct Exchange {
  SystemCallError status = SystemCallError::kUnexpected;
  std::vector<uint8_t> response;
};

base::Async<Exchange> submit(Connection &connection, const std::vector<uint8_t> &sent) {
  auto request = connection.tpm->submitRequest();
  request.setCommand(capnp::Data::Reader(sent.data(), sent.size()));
  auto answered = co_await request.send();
  Exchange exchange;
  exchange.status = answered.status();
  if (answered.ok()) {
    auto response = answered.results().getResponse();
    exchange.response.assign(response.begin(), response.end());
  }
  co_return exchange;
}

base::Task submitInto(Connection &connection, std::vector<uint8_t> sent,
                      std::optional<Exchange> &into) {
  into = co_await submit(connection, sent);
}

base::Async<bool> sleep(base::Executor &executor, std::chrono::nanoseconds delay) {
  auto timer = base::Timer::create();
  timer.setAfter(delay);
  co_return co_await base::Awaitable(executor, timer.handle()) == SystemCallError::kSuccess;
}

// A secret of `size` bytes, each its index plus `first`, so none is zero unless `zeros` asks for
// that many at its end, which the TPM trims from an auth value.
lock::Secret pattern(size_t size, uint8_t first, size_t zeros = 0) {
  lock::Secret secret(size);
  for (size_t at = 0; at < size; ++at) {
    secret.data()[at] = (at + zeros >= size) ? 0 : static_cast<uint8_t>(first + at);
  }
  return secret;
}

bool same(const lock::Secret &first, const lock::Secret &second) {
  return (first.size() == second.size()) &&
         std::equal(first.data(), first.data() + first.size(), second.data());
}

// Lock's half: a secret sealed under an auth value unseals with it, whatever zeros end it, and with
// no other, the wrong one counted against the lockout; a sealed object naming another storage root
// key, or changed, is refused as another TPM's.
base::Async<bool> seal(base::Executor &executor, int &failures) {
  auto check = [&failures](bool okay, const char *what) {
    if (!okay) {
      base::logError("TPM sealing: %s.", what);
      ++failures;
    }
  };

  auto tpm = co_await lock::Tpm::open(executor, 0s);
  if (!tpm) {
    check(false, "Lock could not open the TPM");
    co_return false;
  }

  auto auth = pattern(lock::kTpmAuthSize, 1);
  auto secret = pattern(lock::kTpmSecretSize, 0x80);
  std::vector<uint8_t> sealed;
  check(co_await tpm->seal(auth, secret, sealed) == lock::Unsealed::kUnsealed && !sealed.empty() &&
            sealed.size() <= lock::kMostSealed,
        "a secret was not sealed");

  lock::Secret opened;
  check(co_await tpm->unseal(sealed, auth, opened) == lock::Unsealed::kUnsealed &&
            same(opened, secret),
        "what was sealed did not unseal");

  lock::Lockout before;
  lock::Lockout after;
  check(co_await tpm->lockout(before) && !before.locked && before.most > 1,
        "the lockout could not be read, or leaves no room for a wrong auth value");
  check(co_await tpm->unseal(sealed, pattern(lock::kTpmAuthSize, 2), opened) ==
                lock::Unsealed::kRefused &&
            !opened.size(),
        "a wrong auth value was not refused");
  check(co_await tpm->lockout(after) && (after.failures == before.failures + 1),
        "a wrong auth value was not counted toward the lockout");

  // The first byte of the storage root key's name, past its size and algorithm, and the last of the
  // private area.
  auto other = sealed;
  other[4] ^= 1;
  check(co_await tpm->unseal(other, auth, opened) == lock::Unsealed::kOtherTpm,
        "a secret naming another storage root key was not refused");
  auto changed = sealed;
  changed.back() ^= 1;
  check(co_await tpm->unseal(changed, auth, opened) == lock::Unsealed::kOtherTpm,
        "a changed sealed object was not refused");

  auto trailing = pattern(lock::kTpmAuthSize, 1, 2);
  check(co_await tpm->seal(trailing, secret, sealed) == lock::Unsealed::kUnsealed &&
            co_await tpm->unseal(sealed, trailing, opened) == lock::Unsealed::kUnsealed &&
            same(opened, secret),
        "an auth value ending in zeros did not unseal what it sealed");

  // A password slot sealed as Lock seals one, opened as Lock opens it: the password stretched,
  // the TPM's half unsealed under the auth value derived from it, then the slot.
  const lock::Stretch quick{8 * 1024, 1, 1};
  lock::Stretched made;
  lock::Secret slotAuth;
  std::vector<uint8_t> record;
  lock::Secret wrapping;
  std::string recovery;
  check(lock::stretchNew("tpm password", quick, made) && lock::tpmAuth(made, slotAuth) &&
            co_await tpm->seal(slotAuth, secret, sealed) == lock::Unsealed::kUnsealed &&
            lock::makeStretchedRecord(made, sealed, secret, record, wrapping, recovery),
        "a password slot could not be sealed");
  lock::Stretched typed;
  lock::Secret typedAuth;
  lock::Secret unsealed;
  lock::Secret person;
  check(lock::stretchPassword(record, "tpm password", typed) == lock::Opened::kOpened &&
            lock::tpmAuth(typed, typedAuth) &&
            co_await tpm->unseal(typed.sealedObject, typedAuth, unsealed) ==
                lock::Unsealed::kUnsealed &&
            lock::openStretched(record, typed, unsealed, person) == lock::Opened::kOpened &&
            same(person, wrapping),
        "a password slot sealed to the TPM did not open with the password");
  co_return true;
}

base::Task exercise(base::Executor &executor, int &failures) {
  auto check = [&failures](bool okay, const char *what) {
    if (!okay) {
      base::logError("TPM: %s.", what);
      ++failures;
    }
  };

  auto opened = co_await base::openService(executor, "devices");
  if (!opened.ok()) {
    check(false, "\"devices\" could not be opened");
    executor.stop();
    co_return;
  }
  base::rpc::Client registryTransport(executor, opened.handles.service.take(),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto listing = registry.listRequest();
  listing.setClass("tpm");
  auto listed = co_await listing.send();
  if (!listed.ok() || !listed.results().getDevices().size()) {
    check(false, "no TPM was bound");
    executor.stop();
    co_return;
  }
  std::string name = listed.results().getDevices()[0].cStr();

  auto connect = [&]() -> base::Async<std::optional<Connection>> {
    auto open = registry.openRequest();
    open.setName(name.c_str());
    auto reached = co_await open.send();
    if (!reached.ok()) {
      co_return std::nullopt;
    }
    Connection connection;
    connection.transport = std::make_unique<base::rpc::Client>(
        executor, reached.handles.device.take(), rpc::Tpm::kInterfaceId);
    connection.tpm = std::make_unique<rpc::Tpm::Client>(*connection.transport);
    connection.transport->start();
    co_return connection;
  };

  auto first = co_await connect();
  auto second = co_await connect();
  if (!first || !second) {
    check(false, "the TPM could not be opened");
    executor.stop();
    co_return;
  }

  // Random numbers, which the driver also gave the kernel's generator.
  auto random = co_await submit(*first, getRandom(16));
  check(random.status == SystemCallError::kSuccess && responseCode(random.response) == 0 &&
            random.response.size() == 10 + 2 + 16 &&
            std::any_of(random.response.begin() + 12, random.response.end(),
                        [](uint8_t byte) { return byte != 0; }),
        "TPM2_GetRandom did not give sixteen bytes");

  // A command whose header gives another length is refused before it reaches the TPM.
  auto malformed = getRandom(16);
  malformed.push_back(0);
  check((co_await submit(*first, malformed)).status == SystemCallError::kInvalid,
        "a command longer than its header says was not refused");

  // The first connection holds the TPM, and loads an object; the second's command waits until the
  // first closes, and then finds the object flushed.
  auto primary = co_await submit(*first, createPrimary());
  check(primary.status == SystemCallError::kSuccess && responseCode(primary.response) == 0,
        "TPM2_CreatePrimary failed");
  std::optional<Exchange> waited;
  executor.spawn(submitInto(*second, transientHandles(), waited));
  co_await sleep(executor, 300ms);
  check(!waited, "a second connection's command did not wait for the first to close");
  first->transport->close();
  for (int tries = 0; !waited && (tries < 100); ++tries) {
    co_await sleep(executor, 50ms);
  }
  check(waited && waited->status == SystemCallError::kSuccess &&
            responseCode(waited->response) == 0 && waited->response.size() >= 19 &&
            get32(waited->response.data() + 15) == 0,
        "what the first connection loaded was still there once it closed");

  second->transport->close();
  (void)co_await seal(executor, failures);
  executor.stop();
}
} // namespace
} // namespace desktop::tpm_test

int useTpm() {
  if (desktop::base::commandLineOption("tpmtest") != "required") {
    return 0;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  auto failures = 0;
  executor.spawn(desktop::tpm_test::exercise(executor, failures));
  executor.run();
  return failures;
}
