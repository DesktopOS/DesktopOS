/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System authority object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/system.h>

namespace desktop::kernel {

SystemRef System::create() { return (new System())->makeShared<System>(); }
} // namespace desktop::kernel
