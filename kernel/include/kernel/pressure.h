/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
// It carries no level itself. It signals that the level changed, and systemMemoryInfo reports the
// level, so a watcher woken late reads the current state rather than a backlog. That is also why it
// is an edge object rather than a counting one: nothing consumes a change, and every watcher sees
// each one, as at most one packet until it takes the one it has.
class Pressure : public Object {
public:
  using Rights = PressureRights;

  ObjectType type() const override { return ObjectType::kPressure; }

  // The singleton, created on first call. Returns a reference because callers want a handle, and
  // the singleton keeps its own reference.
  static PressureRef instance();

  // Signals that the level changed. Called from the sweep and from faults that had to reclaim,
  // neither of which holds a lock, so this can wake threads.
  //
  // Does nothing if no one has ever requested a handle, so machines whose programs do not watch
  // pressure never create the object.
  static void moved();

private:
  Pressure() : Object(Kind::kEdge) {}
};
} // namespace desktop::kernel
