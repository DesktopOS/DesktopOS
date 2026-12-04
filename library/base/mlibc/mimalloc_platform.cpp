#include <base/memory.h>
#include <base/system/time.h>
#include <mlibc/tid.hpp>
#include <sched.h>
#include <unistd.h>

extern "C" {

uintptr_t __desktop_mimalloc_thread_id(void) {
  return static_cast<uintptr_t>(mlibc::this_tid()) << 2;
}

long __desktop_mimalloc_allocate(uintptr_t requested, size_t size, uintptr_t *address) {
  return static_cast<long>(
      desktop::base::allocate(requested, size, desktop::MemoryPermissions::kReadWrite, address));
}

long __desktop_mimalloc_release(uintptr_t address, size_t size) {
  return static_cast<long>(desktop::base::release(address, size));
}

long __desktop_mimalloc_decommit(uintptr_t address, size_t size) {
  return static_cast<long>(desktop::base::decommit(address, size));
}

long __desktop_mimalloc_lazy_free(uintptr_t address, size_t size) {
  return static_cast<long>(desktop::base::lazyFree(address, size));
}

uint64_t __desktop_mimalloc_clock_millis(void) {
  uint64_t nanoseconds = 0;
  if (desktop::base::clockGet(desktop::Clock::kMonotonic, &nanoseconds) !=
      desktop::SystemCallError::kSuccess) {
    return 0;
  }
  return nanoseconds / 1000000;
}

void __desktop_mimalloc_stderr(const char *message, size_t length) {
  write(STDERR_FILENO, message, length);
}

void __desktop_mimalloc_yield(void) { sched_yield(); }
}
