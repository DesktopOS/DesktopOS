/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Operator new and delete
 *   Desktop Base Library
 **********************************************************/
#include <base/console.h>
#include <desktop/export.h>
#include <new>
#include <stdlib.h>

// Over malloc, which mlibc supplies. Nothing else in user space defines these, and the C++ library
// a program gets is the freestanding header set -- which declares them and leaves them to whoever
// is being compiled for. Until they exist, a coroutine does not link: its frame is allocated with
// operator new whenever the compiler cannot fold it into the caller, and an async runtime is made
// of coroutines.
//
// Every form, because -fno-exceptions does not stop the compiler emitting a call to the sized or
// aligned delete that matches a new it emitted. A missing one is a link failure in whatever
// happened to use it rather than anything the author of that code did.
//
// A failure here ends the program. That is the one place in user space where running out is fatal
// rather than reported: the throwing forms are the ones the language calls, and there is no
// unwinder to carry a bad_alloc anywhere. A caller that wants to be told asks for nothrow.

// The tag the nothrow forms are selected by. The header declares it and leaves the object to
// whoever supplies the operators, which is here.
namespace std {
Export const nothrow_t nothrow;
} // namespace std

namespace {

void *allocate(size_t size) {
  // Zero bytes still has to be a distinct address, since two objects that exist are never at the
  // same one, and malloc is allowed to answer null.
  auto *memory = malloc(size ? size : 1);
  if (!memory) {
    desktop::base::write("Out of memory in operator new.\n");
    __builtin_trap();
  }

  return memory;
}

void *allocateAligned(size_t size, std::align_val_t alignment) {
  // aligned_alloc wants a size that is a multiple of the alignment, which is not something the
  // caller of a new expression promises.
  auto boundary = static_cast<size_t>(alignment);
  auto rounded = (size + boundary - 1) & ~(boundary - 1);

  auto *memory = aligned_alloc(boundary, rounded ? rounded : boundary);
  if (!memory) {
    desktop::base::write("Out of memory in aligned operator new.\n");
    __builtin_trap();
  }

  return memory;
}
} // namespace

Export void *operator new(size_t size) { return allocate(size); }
Export void *operator new[](size_t size) { return allocate(size); }

Export void *operator new(size_t size, std::align_val_t alignment) {
  return allocateAligned(size, alignment);
}

Export void *operator new[](size_t size, std::align_val_t alignment) {
  return allocateAligned(size, alignment);
}

Export void *operator new(size_t size, const std::nothrow_t &) noexcept {
  return malloc(size ? size : 1);
}

Export void *operator new[](size_t size, const std::nothrow_t &) noexcept {
  return malloc(size ? size : 1);
}

Export void *operator new(size_t size, std::align_val_t alignment,
                          const std::nothrow_t &) noexcept {
  auto boundary = static_cast<size_t>(alignment);
  auto rounded = (size + boundary - 1) & ~(boundary - 1);
  return aligned_alloc(boundary, rounded ? rounded : boundary);
}

Export void *operator new[](size_t size, std::align_val_t alignment,
                            const std::nothrow_t &) noexcept {
  auto boundary = static_cast<size_t>(alignment);
  auto rounded = (size + boundary - 1) & ~(boundary - 1);
  return aligned_alloc(boundary, rounded ? rounded : boundary);
}

// free takes back what any of the above handed out, so the size and alignment a sized or aligned
// delete carries are told to it and ignored. They exist because the compiler calls them.
Export void operator delete(void *memory) noexcept { free(memory); }
Export void operator delete[](void *memory) noexcept { free(memory); }
Export void operator delete(void *memory, size_t) noexcept { free(memory); }
Export void operator delete[](void *memory, size_t) noexcept { free(memory); }
Export void operator delete(void *memory, std::align_val_t) noexcept { free(memory); }
Export void operator delete[](void *memory, std::align_val_t) noexcept { free(memory); }
Export void operator delete(void *memory, size_t, std::align_val_t) noexcept { free(memory); }
Export void operator delete[](void *memory, size_t, std::align_val_t) noexcept { free(memory); }
Export void operator delete(void *memory, const std::nothrow_t &) noexcept { free(memory); }
Export void operator delete[](void *memory, const std::nothrow_t &) noexcept { free(memory); }

Export void operator delete(void *memory, std::align_val_t, const std::nothrow_t &) noexcept {
  free(memory);
}

Export void operator delete[](void *memory, std::align_val_t, const std::nothrow_t &) noexcept {
  free(memory);
}
