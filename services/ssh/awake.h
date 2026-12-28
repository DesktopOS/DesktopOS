/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Staying awake for other computers
 *   SSH Server
 **********************************************************/
#pragma once
#include <chrono>
#include <optional>

namespace desktop::ssh {

// Why the server holds the machine awake (Power.hold), if it does.
enum class Awake {
  No,

  // Other computers can log in, and it is plugged in.
  Reachable,

  // A session was used lately.
  InUse,
};

// How long after a session was last used the machine stays awake for it.
inline constexpr auto kStaysAwake = std::chrono::minutes(15);

// What holds at `now`: `plugged` says the machine is not on its battery, `reachable` that the
// person has it stay awake then (system.power's `awakeForRemoteLogin`), and `used` when any session
// that is still open was last used. See services/ssh.md#staying-awake.
inline Awake awakeFor(bool plugged, bool reachable,
                      std::optional<std::chrono::steady_clock::time_point> used,
                      std::chrono::steady_clock::time_point now) {
  return used && (now - *used < kStaysAwake) ? Awake::InUse
         : plugged && reachable              ? Awake::Reachable
                                             : Awake::No;
}

// The hold's reason, as `battery` and the bar show it after the server's name.
inline const char *reasonFor(Awake awake) {
  return (awake == Awake::InUse) ? "used from another computer" : "other computers can log in";
}
} // namespace desktop::ssh
