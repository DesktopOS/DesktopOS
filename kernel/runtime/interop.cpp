/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include "runtime_int.h"
#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <kernel/layout.h>
#include <kernel/runtime.h>
#include <link.h>
#include <sys/types.h>

namespace desktop::kernel {

// noexcept matches llvm-libc's <dlfcn.h> and <link.h>, which mark every entry point __NOEXCEPT.
extern "C" int dladdr(const void *addr, Dl_info *info) noexcept {
  memset(info, 0, sizeof(*info));
  return 0;
}

// The kernel is the only module. It runs where boot moved it (kernel/layout.md), so it is described
// by its program headers with the slide added to each address and a dlpi_addr of zero, rather than
// the headers as linked and the slide as dlpi_addr: libunwind skips an object whose dlpi_addr is
// above the address it is looking for, which a slide that moves the image down is as an unsigned
// number.
extern "C" int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *info, size_t size, void *data),
                               void *data) noexcept {
  // KernelExecutable has a dynamic initializer, so before _init runs it is still zero. A panic then
  // is when a stack trace matters most, and reading program headers through a null header would
  // fault inside the unwinder, turning it into a recursive panic with the original cause scrolled
  // off screen.
  //
  // Report no modules instead. libunwind finds no unwind information and stops.
  if (!KernelExecutable.ehdr()) {
    return 0;
  }

  // On the caller's stack, since the unwinder runs on whatever stack a throw or a panic is on, from
  // any processor at once. link.ld gives the image five.
  constexpr size_t kMaxHeaders = 8;
  ElfW(Phdr) headers[kMaxHeaders];
  auto count = std::min<size_t>(KernelExecutable.ehdr()->e_phnum, kMaxHeaders);
  for (size_t index = 0; index < count; ++index) {
    headers[index] = *KernelExecutable.phdr(static_cast<ElfW(Half)>(index));
    headers[index].p_vaddr += Layout.slide;
  }

  struct dl_phdr_info info = {};

  info.dlpi_name = KernelExecutable.name();
  info.dlpi_phdr = headers;
  info.dlpi_phnum = static_cast<ElfW(Half)>(count);

  return callback(&info, sizeof(info), data);
}

} // namespace desktop::kernel

/*
 * The stdio backend llvm-libc's baremetal build expects.
 *
 * libc/src/stdio/baremetal/ routes fprintf, printf and vfprintf through __llvm_libc_stdio_write,
 * and libc/src/__support/OSUtil/baremetal/io.cpp defines stdin, stdout and stderr as FILE pointers
 * to the three cookies below. The cookies carry no state (the stream is identified by which one is
 * passed), but all three symbols must exist.
 *
 * The stream is ignored, so stdout and stderr both go to the debug port. All kernel output goes
 * there; program output goes to a terminal, which is a program. See services/output.md.
 */
extern "C" {

struct __llvm_libc_stdio_cookie {
  int unused;
};

__llvm_libc_stdio_cookie __llvm_libc_stdin_cookie;
__llvm_libc_stdio_cookie __llvm_libc_stdout_cookie;
__llvm_libc_stdio_cookie __llvm_libc_stderr_cookie;

// There is no terminal input. Reporting end-of-file makes scanf and friends return EOF instead of
// blocking forever.
ssize_t __llvm_libc_stdio_read(void *, char *, size_t) { return 0; }

ssize_t __llvm_libc_stdio_write(void *, const char *buffer, size_t size) {
  // Usable from the first line of boot on both machines.
  desktop::debugWrite(buffer, size);
  return static_cast<ssize_t>(size);
}

} // extern "C"
