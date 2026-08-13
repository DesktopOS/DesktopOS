/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>

namespace desktop::base {

// Installs a handle to the calling process's own address space and stores it through
// addressSpace.
//
// Handles are process local, so the AddressSpaceHandle processCreate gives a creator names nothing
// inside the process it created; this is how a process reaches its own. Each call installs another
// handle, and every one of them has to be closed.
SystemCall SystemCallError addressSpaceCurrent(AddressSpaceHandle *addressSpace);
} // namespace desktop::base

// At the end rather than beside the other includes: what it defines are the declarations above, so
// it has to come after the types they are written in terms of.
#include <base/system/calls.h>
