/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory pressure object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <kernel/object.h>

namespace desktop::kernel {

class Pressure;
using PressureRef = boost::intrusive_ptr<Pressure>;

// Notifies programs of memory pressure changes so they need not poll. See kernel/memory/memory.md.
//
// One object for the whole system: every process gets a handle to the same one, so a level change
// is one signal rather than one per watcher.
//
// Its signals are the level: exactly one of kSignalPressureNormal, kSignalPressureWarning and
// kSignalPressureCritical is set. A watcher of every change binds all three with kWaitEdge, and
// sees a packet for each level entered, at most one until it takes the one it has; a packet's
// observed signals hold the level when it was queued. Nothing consumes a level, so it is never
// counted.
class Pressure : public Object {
public:
  using Rights = PressureRights;

  ObjectType type() const override { return ObjectType::kPressure; }

  // The singleton, created on first call. Returns a reference because callers want a handle, and
  // the singleton keeps its own reference.
  static PressureRef instance();

  // Sets the signal for the current level. Called after the level changed, from the sweep and from
  // faults that had to reclaim, neither of which holds a lock, so this can report to watchers.
  //
  // Does nothing if no one has ever requested a handle, so machines whose programs do not watch
  // pressure never create the object.
  static void moved();

private:
  explicit Pressure(MemoryPressure level);

  // The signal for a level.
  static uint32_t signalFor(MemoryPressure level);
};
} // namespace desktop::kernel
