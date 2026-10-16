/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System authority
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>

namespace desktop::base {

class SystemRef;

// An owned handle to the authority boot gave the Loader, or the Loader granted a child. There is no
// factory: authority can only be duplicated from a handle that already has it.
using System = Owned<SystemRef>;

class SystemRef : public ObjectRef<SystemTag, SystemRef> {
public:
  using ObjectRef::ObjectRef;
};
} // namespace desktop::base
