/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pageset system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>

namespace desktop::base {

// Creates a pageset, which is a container of memory pages that can be shared and mapped.
//
// The operating system may round the specified size up. On return, pageset will contain a handle to
// the container. A pageset is not mapped anywhere and so has no address until vmarMap places it in
// a virtual memory address range.
// SystemCall SystemCallError pagesetCreate(size_t size, PagesetHandle *pageset);
} // namespace desktop::base
