/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handles
 *   Desktop Base Library
 **********************************************************/
#pragma once

namespace desktop::base {

// Releases a handle, dropping the reference it holds on the kernel object it names; the object is
// destroyed if that was the last one. The result is zero, or a negated errno -- a handle that names
// nothing, whether already closed or never valid, is -EBADF rather than a silent success.
long handleClose(long value);
} // namespace desktop::base
