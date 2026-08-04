/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <exception>

namespace desktop::kernel::syscall {

// The error a call reports for an exception that reached the dispatcher's barrier. Every handler
// sits behind that barrier, which is what lets one throw the way the rest of the kernel does
// instead of translating a failure at every site that can produce one.
//
// Anything it does not recognise is kUnexpected. That is a diagnosis rather than a code with a
// meaning: an exception type the kernel throws and this does not name is a gap here, not a
// condition user mode can do anything about.
SystemCallError errorOf(const std::exception &e);
} // namespace desktop::kernel::syscall
