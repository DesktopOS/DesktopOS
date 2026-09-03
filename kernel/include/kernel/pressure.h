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

// How much room the machine has left, as something a program can be told about rather than have to
// ask for. See kernel/memory/memory.md.
//
// One object for the whole system, because there is one machine and one answer. Every process that
// asks is given a handle to the same one, which is what makes a level change one signal rather than
// one for each watcher.
//
// It carries no level of its own. What it says is that the level has moved, and systemMemoryInfo is
// where the level itself is read -- so a watcher woken late reads what is true when it looks rather
// than a queue of what was true before. That is also why it is a level object and not a counting
// one: nothing takes a change, and everybody watching gets every one.
class Pressure : public Object {
public:
  using Rights = PressureRights;

  ObjectType type() const override { return ObjectType::kPressure; }

  // The one there is, made on the first call and the same one after that. A reference rather than
  // the object, because a handle is what a caller wants and the singleton keeps its own.
  static PressureRef instance();

  // Says the level has moved. Called from the sweep and from a fault that had to reclaim, neither
  // of which holds a lock -- which is what lets this wake threads.
  //
  // Static and quiet when nothing has ever asked for a handle, so that a machine whose programs do
  // not watch pressure never builds the object at all.
  static void moved();

private:
  Pressure() : Object(Kind::kLevel) {}
};
} // namespace desktop::kernel
