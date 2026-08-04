/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>

namespace desktop::base {

// Releases a handle, dropping the reference it holds on the object it names; the object is
// destroyed if that was the last one. A handle that names nothing -- already closed, or whose slot
// has since been reused -- is -kSystemCallErrorBadFile rather than a silent success.
//
// Nothing produces a handle yet, so every call fails today. The table and this call come first
// because a call that hands a handle out has to have somewhere to put it.
//
// This is not the C library's close. The descriptors write accepts are 1 and 2, and they are not
// handles.
//
// A program reaches this through user-include/base/handle.h, which declares the same function: the
// generated stub is the definition, so there is no wrapper in between.
SystemCall long closeHandle(long value);
} // namespace desktop::base
