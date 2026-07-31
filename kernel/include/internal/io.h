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
#include <muon/object.h>
#include <muon/runtime.h>

namespace Desktop::Kernel {
extern ObjectRef Console;
extern ElfExecutable KernelExecutable;
} // namespace Desktop::Kernel
