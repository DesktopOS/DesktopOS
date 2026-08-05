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
//
// A new pageset is empty. Nothing in it is allocated until pagesetAlloc says which pages, and an
// allocated page is produced the first time something touches it through a mapping, so a pageset
// larger than the memory that ends up in it costs only what it takes to describe.
SystemCall SystemCallError pagesetCreate(size_t size, PagesetHandle *pageset);

// Allocates pages within a pageset.
//
// The offset must be a multiple of the page size and the operating system may round the size up.
// The entire range must lie within the pageset.
//
// A page is produced when it is first touched through a mapping rather than here, so a range larger
// than the memory that ends up in it costs nothing until it is used. A page that is already
// allocated is left as it is, which is what makes allocating over what is already allocated free of
// charge, and is also why this says nothing about which pages within the range it produced.
//
// If any part of the operation fails, the entire call fails and the pageset remains unchanged.
SystemCall SystemCallError pagesetAlloc(PagesetHandle pageset, size_t offset, size_t size);
} // namespace desktop::base
