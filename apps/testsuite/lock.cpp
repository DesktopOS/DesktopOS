/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test suite
 *   Desktop Core Program
 **********************************************************/
#include "../../services/lock/slots.h"

#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

// The person's record and the locked session; see services/lock.md.
namespace {

namespace lock = desktop::lock;

// Argon2id at its least, which the bounds allow and which keeps the test quick.
constexpr lock::Stretch kQuick{8 * 1024, 1, 1};
} // namespace

// The slots a key area holds, over libcrypto: a record made under a password opens with it and
// with its recovery key and with nothing else, gives the same wrapping key both ways and no volume
// key, keeps its recovery slot when its password changes, and refuses the old password then. A
// password slot sealed to a TPM opens in steps with the TPM's secret, and not without it.
int useKeySlots() {
  int failures = 0;
  auto check = [&](bool held, const char *what) {
    if (!held) {
      desktop::base::logError("Key slots: %s", what);
      ++failures;
    }
  };

  std::vector<uint8_t> record;
  lock::Secret wrapping;
  std::string recovery;
  if (!lock::makeRecord("first password", kQuick, record, wrapping, recovery)) {
    check(false, "a record could not be made");
    return failures;
  }
  check(lock::hasPassword(record), "a record has a password slot");
  check(!lock::hasPassword({}), "no record has no password slot");

  lock::Secret opened;
  check(lock::openPassword(record, "first password", opened) == lock::Opened::kOpened &&
            std::equal(opened.data(), opened.data() + opened.size(), wrapping.data()),
        "the password does not give the wrapping key");
  check(lock::openPassword(record, "second password", opened) == lock::Opened::kRefused,
        "a wrong password was not refused");
  check(lock::openRecovery(record, recovery, opened) == lock::Opened::kOpened &&
            std::equal(opened.data(), opened.data() + opened.size(), wrapping.data()),
        "the recovery key does not give the wrapping key");

  std::vector<lock::VolumeKey> keys;
  check(lock::volumeKeys(record, wrapping, keys) == lock::Opened::kOpened && keys.empty(),
        "a record of a volume in the clear holds a volume key");

  std::vector<uint8_t> changed;
  check(lock::setPassword(record, "second password", kQuick, wrapping, changed),
        "the password could not be changed");
  check(lock::openPassword(changed, "first password", opened) == lock::Opened::kRefused,
        "the old password still opens the record");
  check(lock::openPassword(changed, "second password", opened) == lock::Opened::kOpened,
        "the new password does not open the record");
  check(lock::openRecovery(changed, recovery, opened) == lock::Opened::kOpened,
        "changing the password lost the recovery slot");

  auto damaged = changed;
  damaged[damaged.size() - 1] ^= 1;
  check(lock::openRecovery(damaged, recovery, opened) == lock::Opened::kRefused,
        "a changed slot gave a key");

  // A slot sealed to a TPM, its sealed object here only bytes and the TPM's secret given: the plain
  // functions refuse it, and the password opens it in steps with that secret and no other.
  lock::Stretched made;
  lock::Secret secret(32);
  std::fill(secret.data(), secret.data() + secret.size(), 9);
  const std::vector<uint8_t> object(100, 7);
  std::vector<uint8_t> sealed;
  lock::Secret sealedWrapping;
  std::string sealedRecovery;
  check(lock::stretchNew("sealed password", kQuick, made) &&
            lock::makeStretchedRecord(made, object, secret, sealed, sealedWrapping, sealedRecovery),
        "a record sealed to a TPM could not be made");
  check(lock::hasPassword(sealed) && lock::sealedToTpm(sealed) && !lock::sealedToTpm(record),
        "a record sealed to a TPM does not say so");
  check(lock::openPassword(sealed, "sealed password", opened) == lock::Opened::kSealed,
        "a slot sealed to a TPM was opened without it");

  lock::Stretched typed;
  check(lock::stretchPassword(sealed, "sealed password", typed) == lock::Opened::kOpened &&
            typed.sealed && (typed.sealedObject == object) && lock::passwordSlotIs(sealed, typed),
        "a sealed slot did not give what the TPM sealed");
  check(lock::openStretched(sealed, typed, secret, opened) == lock::Opened::kOpened &&
            std::equal(opened.data(), opened.data() + opened.size(), sealedWrapping.data()),
        "the password and the TPM's secret do not open a sealed slot");
  lock::Secret other(32);
  check(lock::openStretched(sealed, typed, other, opened) == lock::Opened::kRefused,
        "another secret opened a sealed slot");
  lock::Stretched wrong;
  check(lock::stretchPassword(sealed, "other password", wrong) == lock::Opened::kOpened &&
            lock::openStretched(sealed, wrong, secret, opened) == lock::Opened::kRefused,
        "another password opened a sealed slot");
  check(lock::openRecovery(sealed, sealedRecovery, opened) == lock::Opened::kOpened,
        "the recovery key does not open a sealed record");

  // The check the lock screen keeps, which needs neither.
  lock::PasswordCheck kept;
  check(lock::makeCheck(typed, kept) && lock::checkPassword(kept, "sealed password") &&
            !lock::checkPassword(kept, "other password"),
        "the password check does not tell the password from another");

  // Back to the password alone, keeping the rest.
  std::vector<uint8_t> unsealed;
  check(lock::setStretchedPassword(sealed, typed, {}, lock::Secret(), sealedWrapping, unsealed) &&
            !lock::sealedToTpm(unsealed) &&
            lock::openPassword(unsealed, "sealed password", opened) == lock::Opened::kOpened &&
            lock::openRecovery(unsealed, sealedRecovery, opened) == lock::Opened::kOpened,
        "a sealed slot could not be made the password's alone");
  return failures;
}

// The locked session: a lock window opened while the session is unlocked stays hidden; locking
// hides every other window and gives it focus; unlocking gives focus back. Only a holder of
// windows:lock may ask, and there is one lock window at a time. The Lock service, which also
// watches, finds the window taken and shows none of its own.
int useLockedSession() {
  using desktop::window::Input;
  using desktop::window::Role;
  using desktop::window::Window;
  desktop::base::Executor executor;
  Window tiled(executor), screen(executor), second(executor);
  int failures = 0;
  executor.spawn([](desktop::base::Executor &executor, Window &tiled, Window &screen,
                    Window &second, int &failures) -> desktop::base::Task {
    auto check = [&](bool held, const char *what) {
      if (!held) {
        desktop::base::logError("Locked session: %s", what);
        ++failures;
      }
    };
    // Until every kind has arrived, which may be in one batch or several.
    std::vector<desktop::window::Event> events;
    auto waitFor = [&](Window &window, std::vector<Input> kinds) -> desktop::base::Async<bool> {
      while (!kinds.empty() && co_await window.input(events)) {
        for (const auto &event : events) {
          std::erase(kinds, event.kind);
        }
      }
      co_return kinds.empty();
    };

    auto opened = co_await desktop::base::openService(executor, "windows");
    if (!opened.ok() || !co_await tiled.open("Locked neighbour")) {
      check(false, "the compositor could not be reached");
      executor.stop();
      co_return;
    }
    desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                         desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client compositor(transport);
    transport.start();

    check(co_await waitFor(tiled, {Input::kFocused}), "the neighbour starts focused");
    // A secret copied does not outlast the lock.
    check(
        co_await tiled.writeClipboard("hunter2", {.keep = desktop::window::ClipboardKeep::kSecret}),
        "a secret could not be copied");
    auto state = co_await compositor.lockedRequest().send();
    check(state.ok() && !state.results().getLocked(), "the session starts unlocked");
    auto generation = state.ok() ? state.results().getGeneration() : 0;

    if (!co_await screen.open("Lock screen", Role::kLock)) {
      check(false, "the suite could not open a lock window");
      transport.close();
      executor.stop();
      co_return;
    }
    check(!co_await second.open("Second lock screen", Role::kLock),
          "a second lock window is refused");

    check((co_await compositor.lockRequest().send()).ok(), "locking was refused");
    check(co_await waitFor(tiled, {Input::kHidden}), "locking hides the neighbour");
    check(co_await waitFor(screen, {Input::kFocused}), "the lock window takes focus");
    auto request = compositor.lockedRequest();
    request.setSince(generation);
    state = co_await request.send();
    check(state.ok() && state.results().getLocked(), "the session does not say it is locked");
    auto insertion = compositor.insertTextRequest();
    insertion.setText("typed");
    check((co_await insertion.send()).status() == desktop::SystemCallError::kNotReady,
          "text cannot be inserted while the session is locked");

    check((co_await compositor.unlockRequest().send()).ok(), "unlocking was refused");
    check(co_await waitFor(tiled, {Input::kShown, Input::kFocused}),
          "unlocking shows the neighbour again and gives it focus back");
    std::string secret = "unread";
    check(co_await tiled.readClipboard(secret) && secret.empty(),
          "a secret copied before the lock is still on the clipboard after it");

    screen.close();
    tiled.close();
    transport.close();
    executor.stop();
  }(executor, tiled, screen, second, failures));
  executor.run();
  return failures;
}

// Once the session has its user volume, nothing waits for one, none is offered, and no other can be
// made it, whoever asks.
int useUserVolumes() {
  desktop::base::Executor executor;
  int failures = 0;
  executor.spawn([](desktop::base::Executor &executor, int &failures) -> desktop::base::Task {
    auto check = [&](bool held, const char *what) {
      if (!held) {
        desktop::base::logError("User volumes: %s", what);
        ++failures;
      }
    };
    auto opened = co_await desktop::base::openService(executor, "vfs");
    if (!opened.ok()) {
      check(false, "the namespace could not be reached");
      executor.stop();
      co_return;
    }
    desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                         desktop::rpc::Vfs::kInterfaceId);
    desktop::rpc::Vfs::Client vfs(transport);
    transport.start();

    auto users = co_await vfs.userVolumesRequest().send();
    check(users.ok() && users.results().getGeneration() && !users.results().getWaiting() &&
              !users.results().getVolumes().size(),
          "a running session still waits for its user volume");
    auto choice = vfs.chooseUserRequest();
    choice.setTarget("/Volumes/BOOT");
    check((co_await choice.send()).status() == desktop::SystemCallError::kNotReady,
          "a running session took another user volume");
    transport.close();
    executor.stop();
  }(executor, failures));
  executor.run();
  return failures;
}
