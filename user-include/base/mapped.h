/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Copying out of mapped files
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <desktop/export.h>
#include <stddef.h>

// C linkage, like the system calls: the copy is one routine of the base library's, which the kernel
// knows by its address.
extern "C" Export long __desktop_copyMapped(void *into, const void *from, size_t size,
                                            size_t *copied);

namespace desktop::base {

// Copies `size` bytes out of a mapping whose pages a pager supplies, as a file's are, into memory
// that does not overlap it. A page the pager fails, as for a disk that cannot read it or a server
// that does not answer, would end the program as an ordinary load from it does; this returns why it
// failed instead. Costs what memcpy does when nothing fails, with no system call.
//
// `copied` is how many bytes from the start were copied: `size` with kSuccess, and otherwise up to
// the first page that could not be had. kFault says that a page of `into` could not be had, itself
// one a pager serves. An address nothing maps raises an exception, as with any load or store.
//
// A pager that takes long to fail is waited for up to twice. See
// kernel/exceptions.md#recovering-from-a-failed-page.
inline SystemCallError copyMapped(void *into, const void *from, size_t size, size_t *copied) {
  return static_cast<SystemCallError>(__desktop_copyMapped(into, from, size, copied));
}
} // namespace desktop::base
