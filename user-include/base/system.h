/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System authority
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>

namespace desktop::base {

class SystemRef;

// An owned name for the authority boot gave the Loader or the Loader granted to a child. There is
// no factory: authority can only be duplicated from a handle that already carries it.
using System = Owned<SystemRef>;

class SystemRef : public ObjectRef<SystemTag, SystemRef> {
public:
  using ObjectRef::ObjectRef;
};
} // namespace desktop::base
