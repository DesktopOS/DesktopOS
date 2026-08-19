/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include "runtime_int.h"
#include <cstring>
#include <dlfcn.h>
#include <kernel/console.h>
#include <kernel/runtime.h>
#include <link.h>
#include <sys/types.h>

namespace desktop::kernel {

// noexcept on these two matches the declarations in llvm-libc's <dlfcn.h> and
// <link.h>, which mark every entry point __NOEXCEPT. musl's headers did not,
// which is why the specifiers are new here.
extern "C" int dladdr(const void *addr, Dl_info *info) noexcept {
  memset(info, 0, sizeof(*info));
  return 0;
}

// The kernel is the only module there is, and it runs at the address it was linked for, so
// dlpi_addr stays zero and libunwind finds GNU_EH_FRAME where the program header puts it.
extern "C" int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *info, size_t size, void *data),
                               void *data) noexcept {
  // KernelExecutable has a dynamic initializer, so between the start of the image and the call to
  // _init there is a window in which it is still zero. A panic in that window is exactly when a
  // stack trace is worth most, and reading program headers through a null image header turns it
  // into a second fault inside the unwinder -- which is what a recursive panic looks like from the
  // outside, with the original cause already off the top of the screen.
  //
  // Report no modules instead. libunwind then finds no unwind information and stops, which is the
  // truth: nothing has told it where the module is yet.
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
 * The stdio backend llvm-libc's baremetal build expects, and the replacement for
 * the writev that used to sit above.
 *
 * Under musl the chain was printf -> vfprintf -> __stdout_write -> __stdio_write
 * -> writev, and writev ignored its fd and wrote every stream to the console. So
 * printf has always gone to the screen, and it still does: only the plumbing in
 * front of the console has changed.
 *
 * llvm-libc replaces that chain with two vendor hooks. libc/src/stdio/baremetal/
 * routes fprintf, printf and vfprintf through __llvm_libc_stdio_write, and
 * libc/src/__support/OSUtil/baremetal/io.cpp defines stdin, stdout and stderr as
 * FILE pointers aimed at the three cookies below. The cookies carry no state --
 * the stream is identified by which one is passed -- but all three symbols have
 * to exist.
 *
 * The fd is ignored here exactly as writev ignored it, so stdout and stderr both
 * land on the console. That reaches the serial port too, because the console
 * mirrors everything it is given -- see console::write.
 */
extern "C" {

struct __llvm_libc_stdio_cookie {
  int unused;
};

__llvm_libc_stdio_cookie __llvm_libc_stdin_cookie;
__llvm_libc_stdio_cookie __llvm_libc_stdout_cookie;
__llvm_libc_stdio_cookie __llvm_libc_stderr_cookie;

// There is no console input. Reporting end-of-file is the honest answer and is
// what leaves scanf and friends returning EOF rather than blocking forever.
ssize_t __llvm_libc_stdio_read(void *, char *, size_t) { return 0; }

ssize_t __llvm_libc_stdio_write(void *, const char *buffer, size_t size) {
  // The framebuffer is not mapped until the memory manager builds the kernel
  // page tables, so there is a window at the start of boot with no console.
  // Serial is the only output there is at that point, and it is where the
  // console would have sent this anyway, so early printf output joins the same
  // log rather than being dropped.
  if (!desktop::kernel::console::isInitialized()) {
    desktop::debugWrite(buffer, size);
    return static_cast<ssize_t>(size);
  }

  desktop::kernel::console::write(buffer, size);
  return static_cast<ssize_t>(size);
}

} // extern "C"
