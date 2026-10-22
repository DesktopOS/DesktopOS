/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <base/system/debug.h>
#include <base/system/vmar.h>
#include <cerrno>
#include <cstdint>
#include <dlfcn.h>
#include <sys/mman.h>

// mprotect of a program's own image, as V8 freezes its flags after initialization: writable data
// made read-only, inaccessible and writable again, in the program and in an object opened later,
// and nothing made executable or writable beyond what its segment was placed with. The suite has
// `jit`, so its own memory may be made executable; its image still may not. See
// library/loader.md#protecting-the-image.
namespace desktop::image_protection_test {
namespace {
constexpr size_t kPageSize = 0x1000;

// A page of the program's writable data and one of its read-only data, each a page of its own.
alignas(kPageSize) char DataPage[kPageSize] = {1};
alignas(kPageSize) const char ReadOnlyPage[kPageSize] = {1};

struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Image protection: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }

  // mprotect failing with `error`.
  bool refused(void *address, size_t size, int protection, int error, const char *message) {
    errno = 0;
    return check((mprotect(address, size, protection) == -1) && (errno == error), message);
  }
};

// Whether a system call can read the byte at `address`, which is whether the process could. The
// byte goes to the debug console.
bool readable(const void *address) {
  size_t read = 0;
  return base::debugWrite(address, 1, &read) != SystemCallError::kFault;
}

// Whether a system call can write a result to `address`. If it can, it writes a zero size_t there.
bool writable(void *address) {
  return base::debugWrite("", 0, static_cast<size_t *>(address)) != SystemCallError::kFault;
}

void *pageOf(const void *address) {
  return reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(address) & ~(kPageSize - 1));
}

// Read-only, inaccessible and writable again, keeping what it held, and never executable.
void freeze(Checks &checks, char *page, const char *where) {
  base::logInfo("Image protection: a page of %s at %p.", where, page);
  page[kPageSize / 2] = 5;

  if (checks.check(!mprotect(page, kPageSize, PROT_READ), "making data read-only")) {
    checks.check(readable(page) && !writable(page), "read-only data is readable and not writable");
  }

  checks.refused(page, kPageSize, PROT_READ | PROT_EXEC, EACCES, "data made executable");
  checks.refused(page, kPageSize, PROT_READ | PROT_WRITE | PROT_EXEC, EACCES,
                 "data made writable and executable");

  if (checks.check(!mprotect(page, kPageSize, PROT_NONE), "making data inaccessible")) {
    checks.check(!readable(page), "inaccessible data is readable");
  }

  if (checks.check(!mprotect(page, kPageSize, PROT_READ | PROT_WRITE), "making data writable")) {
    checks.check(page[kPageSize / 2] == 5, "data kept its contents");
    checks.check(writable(page), "data is writable again");
  }
}

void useProgram(Checks &checks) {
  freeze(checks, DataPage, "the program's data");

  // Its read-only data and its code were placed without write, and its code is the Loader's: none
  // of these change anything, so a mistake shows as a failed check rather than a fault.
  auto readOnly = const_cast<char *>(ReadOnlyPage);
  checks.refused(readOnly, kPageSize, PROT_READ | PROT_WRITE, EACCES,
                 "read-only data made writable");
  checks.check(!writable(readOnly), "read-only data is writable");

  auto code = pageOf(reinterpret_cast<const void *>(&useProgram));
  checks.refused(code, kPageSize, PROT_READ | PROT_EXEC, EACCES, "code protected executable");
  checks.refused(code, kPageSize, PROT_READ | PROT_WRITE | PROT_EXEC, EACCES, "code made writable");

  // A range no one reservation holds: past the end of the program's, and below the arena.
  checks.refused(DataPage, 1ull << 40, PROT_READ, ENOMEM, "a range past the image was protected");
  checks.refused(reinterpret_cast<void *>(kUserArenaStart - kPageSize), kPageSize, PROT_READ,
                 ENOMEM, "memory in no reservation was protected");
}

// The test plugin's page of data, in an object the Loader placed after start-up.
void useOpened(Checks &checks) {
  auto handle = dlopen("libtestplugin.so", RTLD_NOW);
  if (!checks.check(handle, "opening libtestplugin.so")) {
    return;
  }

  auto page = static_cast<char *>(dlsym(handle, "pluginPage"));
  if (checks.check(page && !(reinterpret_cast<uintptr_t>(page) % kPageSize),
                   "finding the plugin's page")) {
    freeze(checks, page, "an opened object's data");
  }

  dlclose(handle);
}
} // namespace
} // namespace desktop::image_protection_test

int useImageProtection() {
  using namespace desktop::image_protection_test;
  Checks checks;
  useProgram(checks);
  useOpened(checks);
  return checks.failures;
}
