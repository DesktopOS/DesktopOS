/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Power client
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <string>
#include <vector>

// The client half of services/power/power.capnp, for programs written in straight-line code.
//
// Synchronous, the way desktop::stats is and for the same reason: what a command-line program wants
// is an answer and not an executor. A program that already has one -- the shell -- speaks the
// schema directly instead, because it also wants `watch`, which has nowhere to go in an interface
// shaped like this.
namespace desktop::power {

// One battery, as services/power/power.capnp describes it. The fields and their units are
// documented there; this is the same shape in C++.
struct Battery {
  std::string path;
  std::string model;
  std::string serial;
  uint32_t remaining = 0;
  uint32_t lastFull = 0;
  uint32_t designCapacity = 0;
  uint32_t rate = 0;
  uint32_t seconds = 0;

  // 255 is a battery whose last full charge the firmware will not say, which must be drawn as no
  // reading rather than as empty.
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

// What the machine says about its power. False for a machine with no power service to ask.
Export bool readStatus(Status &into);

// Stops or restarts the machine, and **answers only when it did not**. `error` receives the
// SystemCallError naming the step that refused; a caller that gets a return at all is one whose
// machine is still running.
Export bool shutdown(const char *reason, long &error);
Export bool restart(const char *reason, long &error);
} // namespace desktop::power
