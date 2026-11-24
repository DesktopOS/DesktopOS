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
// key, keeps its recovery slot when its password changes, and refuses the old password then.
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

    check((co_await compositor.unlockRequest().send()).ok(), "unlocking was refused");
    check(co_await waitFor(tiled, {Input::kShown, Input::kFocused}),
          "unlocking shows the neighbour again and gives it focus back");

    screen.close();
    tiled.close();
    transport.close();
    executor.stop();
  }(executor, tiled, screen, second, failures));
  executor.run();
  return failures;
}
