/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Child processes
 *   Desktop Test Suite
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <functional>

// Runs a copy of TestSuite as a child, for tests that need a process to fault, be suspended or be
// debugged without disturbing the suite. Defined in testsuite.cpp.
namespace desktop {

// How a child is launched: `debug` gives the launcher every right to it and starts it suspended,
// and `crashHandler` routes its unhandled exceptions to a channel the watcher reads. See
// Loader.launch in services/loader/loader.capnp. `opened` starts it through the Open service, as a
// person's command line is (Open.command), rather than from the suite, so its crash is not a
// helper's (services/crashreporter.md#helpers); it takes neither of the others.
struct ChildOptions {
  bool debug = false;
  bool crashHandler = false;
  bool opened = false;

  // One "NAME=value" for the child's environment, or null.
  const char *environment = nullptr;
};

// A launched child as its watcher sees it. A watcher closes `suspension`, if valid, when the child
// may run; what it leaves open is closed after it returns.
struct LaunchedChild {
  ProcessHandle process;
  ChannelHandle crashes;
  SuspendHandle suspension;
};

// Launches TestSuite with `argument`, runs `watch` on it if given, and checks it exits with
// `expected`. Returns the number of failures.
int runTestSuiteChild(const char *argument, long expected, ChildOptions options,
                      const std::function<int(LaunchedChild &)> &watch);
} // namespace desktop
