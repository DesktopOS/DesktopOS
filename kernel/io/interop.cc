/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace Desktop::Kernel {

ObjectRef Console;

//
// noexcept on these two matches the declarations in llvm-libc's <dlfcn.h> and
// <link.h>, which mark every entry point __NOEXCEPT. musl's headers did not,
// which is why the specifiers are new here.
//
extern "C" int dladdr(const void *addr, Dl_info *info) noexcept {
  memset(info, 0, sizeof(*info));
  return 0;
}

extern "C" int dl_iterate_phdr(int (*callback)(struct dl_phdr_info *info, size_t size, void *data),
                               void *data) noexcept {
  int value = 0;

  Lock::Region lock(ModulesLock, Lock::Access::Shared);

  for (auto elf = Modules.begin(); elf != Modules.end(); ++elf) {
    struct dl_phdr_info info = {};

    //
    // All modules except the kernel need to supply a base address in order to fix up the
    // GNU_EH_FRAME address.
    //
    if (elf != Modules.begin()) {
      info.dlpi_addr = reinterpret_cast<ElfW(Addr)>(elf->Base());
    }

    info.dlpi_name = elf->Name();
    info.dlpi_phdr = elf->Phdr(0);
    info.dlpi_phnum = elf->Ehdr()->e_phnum;

    value = callback(&info, sizeof(info), data);
    if (value) {
      return value;
    }
  }

  return value;
}

} // namespace Desktop::Kernel

/*
 * The stdio backend llvm-libc's baremetal build expects, and the replacement for
 * the writev that used to sit above.
 *
 * Under musl the chain was printf -> vfprintf -> __stdout_write -> __stdio_write
 * -> writev, and writev ignored its fd and wrote every stream to the Console
 * object. So printf has always gone to the screen, and it still does: only the
 * plumbing in front of Console->Write has changed.
 *
 * llvm-libc replaces that chain with two vendor hooks. libc/src/stdio/baremetal/
 * routes fprintf, printf and vfprintf through __llvm_libc_stdio_write, and
 * libc/src/__support/OSUtil/baremetal/io.cpp defines stdin, stdout and stderr as
 * FILE pointers aimed at the three cookies below. The cookies carry no state --
 * the stream is identified by which one is passed -- but all three symbols have
 * to exist.
 *
 * The fd is ignored here exactly as writev ignored it, so stdout and stderr both
 * land on the Console. Serial is not involved: that is DbgPrintf's channel, and
 * kernel/debug/serial.cpp remains the only thing that writes to the port.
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
  //
  // Console is null until InitializeConsole runs, roughly halfway through
  // boot/main.cpp. The old writev would have faulted on a printf before that
  // point; dropping the output is no worse and cannot take the kernel down.
  // Early boot has DbgPrintf, which does not depend on any of this.
  //
  if (!Desktop::Kernel::Console) {
    return 0;
  }

  return static_cast<ssize_t>(Desktop::Kernel::Console->Write(buffer, size));
}

} // extern "C"
