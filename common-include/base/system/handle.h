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
SystemCall long handleClose(long value);
} // namespace desktop::base
