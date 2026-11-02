/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exceptions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/object.h>
#include <base/system/exception.h>

namespace desktop::base {

class ExceptionRef;

// An exception a handler holds, which keeps its thread stopped until it is decided or closed;
// closing it passes it on. See kernel/exceptions.md.
using Exception = Owned<ExceptionRef>;

class ExceptionRef : public ObjectRef<ExceptionTag, ExceptionRef> {
public:
  using ObjectRef::ObjectRef;

  void resolve(ExceptionResolution resolution) const {
    check(exceptionResolve(handle(), resolution));
  }
};
} // namespace desktop::base
