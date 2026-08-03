/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Input/output support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/list.hpp>
#include <cstdint>
#include <desktop/object.h>
#include <desktop/runtime.h>

namespace desktop::kernel {
extern ObjectRef Console;
extern ElfExecutable KernelExecutable;
} // namespace desktop::kernel
