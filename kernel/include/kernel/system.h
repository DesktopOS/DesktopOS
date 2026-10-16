/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// The root of authority for operations that do not start from another kernel object. No system call
// creates one: boot gives the initial Loader the only all-rights handle, and weaker handles are
// derived by ordinary duplication and transfer.
//
// It has no state and cannot be waited on. The object's identity is the authority; the rights
// belong to the handle, as for every object.
class System : public Object {
public:
  using Rights = SystemRights;

  ObjectType type() const override { return ObjectType::kSystem; }

  static SystemRef create();

private:
  System() = default;
};
} // namespace desktop::kernel
