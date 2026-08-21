/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System authority object
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/intrusive_ptr.hpp>
#include <kernel/object.h>

namespace desktop::kernel {

class System;
using SystemRef = boost::intrusive_ptr<System>;

// The root of authority over operations that do not begin with another kernel object. There is no
// syscall that creates one: boot gives the initial Loader the only all-rights handle, and ordinary
// handle duplication and transfer are how weaker names travel from there.
//
// It carries no state and is not waitable. Its identity is the authority; the rights belong to the
// handle naming it, as they do for every other object.
class System : public Object {
public:
  using Rights = SystemRights;

  ObjectType type() const override { return ObjectType::kSystem; }

  static SystemRef create();

private:
  System() = default;
};
} // namespace desktop::kernel
