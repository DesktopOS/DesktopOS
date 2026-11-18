/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Power client
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <string>
#include <vector>

// A synchronous client for services/power/power.capnp.
//
// Synchronous like desktop::stats, since command-line programs want an answer, not an executor.
// Programs that have an executor (the shell) use the schema directly, which also gives them
// `watch`.
namespace desktop::power {

// One battery, as services/power/power.capnp describes it; see there for fields and units.
struct Battery {
  std::string path;
  std::string model;
  std::string serial;
  uint32_t remaining = 0;
  uint32_t lastFull = 0;
  uint32_t designCapacity = 0;
  uint32_t rate = 0;
  uint32_t seconds = 0;
  uint32_t voltage = 0;

  // 255 means the firmware does not report the last full charge; show it as no reading, not empty.
  uint8_t percent = 255;
  bool installed = false;
  bool milliwattHours = true;
  bool discharging = false;
  bool charging = false;
  bool critical = false;
};

struct Status {
  std::vector<Battery> batteries;
  bool acPresent = false;
  bool acOnline = false;
};

// The machine's power status, from `power.status`, which a program that only reads it declares in
// its manifest's `uses` rather than `power`. False if there is no power service.
Export bool readStatus(Status &into);

// Shuts down or restarts the machine, and only returns on failure. `error` receives the
// SystemCallError for the step that failed; any return means the machine is still running.
// Pass `readyToStop` only after this process has finished its writes: the Power service may end
// it without the app grace wait while other apps are closing.
Export bool shutdown(const char *reason, long &error, bool readyToStop = false);
Export bool restart(const char *reason, long &error, bool readyToStop = false);

// What a suspend left behind once the machine woke; see Power.suspend.
struct Woken {
  // Devices `force` left as they were, since their drivers cannot bring them back.
  uint32_t refused = 0;

  // Devices whose drivers failed to bring them back. The log names them.
  uint32_t failed = 0;
};

// Suspends the machine to RAM and returns once it has woken: true then, even if a device did not
// come back, which `woken` counts; or false with `error` the SystemCallError that kept it awake
// (kNoCall if this machine cannot suspend). `force` suspends even if a device's driver cannot bring
// it back; see Power.suspend.
Export bool suspend(const char *reason, long &error, bool force = false, Woken *woken = nullptr);
} // namespace desktop::power
