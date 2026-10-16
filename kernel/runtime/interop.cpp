/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include "runtime_int.h"
#include <cstring>
#include <dlfcn.h>
#include <kernel/runtime.h>
#include <link.h>
#include <sys/types.h>

namespace desktop::kernel {

// noexcept matches llvm-libc's <dlfcn.h> and <link.h>, which mark every entry point __NOEXCEPT.
extern "C" int dladdr(const void *addr, Dl_info *info) noexcept {
  memset(info, 0, sizeof(*info));
  return 0;
}

// The kernel is the only module and runs at its link address, so dlpi_addr is zero and libunwind
// finds GNU_EH_FRAME where the program header says.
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

  struct dl_phdr_info info = {};

  info.dlpi_name = KernelExecutable.name();
  info.dlpi_phdr = KernelExecutable.phdr(0);
  info.dlpi_phnum = KernelExecutable.ehdr()->e_phnum;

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
