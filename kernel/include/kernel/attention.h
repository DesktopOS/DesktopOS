/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Attention object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/attention.h>
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <cstdint>
#include <kernel/object.h>

namespace desktop::kernel {

class Attention;
typedef boost::intrusive_ptr<Attention> AttentionRef;

// A process's attention object: the events posted to it that the process catches, as signals, and
// the action it chose for each. See common-include/base/system/attention.h for the contract and
// kernel/attention.md for the design.
//
// It does not know its process. Whatever posts or changes an action is told when the process must
// end and ends it, since ending a process is the caller's to do outside this object's lock.
class Attention : public Object {
public:
  using Rights = AttentionRights;

  ObjectType type() const override { return ObjectType::kAttention; }

  static AttentionRef create();

  // Applies the actions for `events`: sets the caught ones, drops the ignored ones and any whose
  // default does nothing. Returns true, with the exit code, if the default for one of them ends the
  // process; the caught ones are still set.
  bool post(uint32_t events, long &exitCode);

  // Clears whichever of `events` are set and returns them.
  uint32_t take(uint32_t events);

  // Sets the action for `events`. Returns true, with the exit code, if one was waiting to be taken
  // and its default, which it now has, ends the process.
  bool setAction(uint32_t events, AttentionAction action, long &exitCode);

private:
  Attention();

  // The exit code the default action for `events` ends the process with, or zero if it ends it for
  // none of them. The lowest event decides, so a post naming several is reported as one.
  static long defaultExitCode(uint32_t events);

  // The events the process catches and ignores; the rest take their default. Under lock_.
  uint32_t caught_ = 0;
  uint32_t ignored_ = 0;
};
} // namespace desktop::kernel
