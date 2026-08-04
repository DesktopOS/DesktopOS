/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handles and the handle system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <stdint.h>

// The handle types are desktop:: rather than desktop::base:: because both sides of a call name
// them, and the generated kernel handlers sit in desktop::kernel::syscall -- which does not nest
// inside desktop::base and so would not find a name declared there.
namespace desktop {

// A process-local name for a kernel object, and the argument type of a call that takes a handle of
// any kind. Only the kernel can say what one names, the value being a slot and a generation that it
// alone interprets, so nothing here reads it apart from the test for zero.
class Handle {
public:
  constexpr Handle() = default;
  constexpr explicit Handle(uint64_t value) : value_(value) {}

  // Necessary rather than sufficient. A handle that passes this may still name nothing, having been
  // closed or never opened, and that is -kSystemCallErrorBadFile from the call given it.
  constexpr bool isValid() const { return value_ != 0; }

  constexpr explicit operator uint64_t() const { return value_; }

  // The cast tools/syscalls.py emits on the way into an argument register, and the reason it needs
  // to know nothing about this type.
  constexpr explicit operator long() const { return static_cast<long>(value_); }

private:
  // Register width, though a handle occupies thirty-two bits of it. Narrowing on the way in would
  // discard the bits that made a wide value invalid and hand the kernel a well formed handle to act
  // on, so the truncation belongs to the handler, once it has refused what does not fit.
  uint64_t value_ = 0;
};

// A handle that names one kind of object. Tag is never defined and exists only so that two of these
// are unrelated types.
//
// Each converts to Handle, so a call taking a handle of any kind takes one of these unchanged,
// while the other direction -- and every crossing from one kind to another -- has to be written
// out. Deriving rather than wrapping is what makes that conversion free: the slice has nothing to
// lose.
template <typename Tag> class TypedHandle : public Handle {
public:
  constexpr TypedHandle() = default;
  constexpr explicit TypedHandle(uint64_t value) : Handle(value) {}
};

// Deduced from both operands rather than taking two Handles, so that handles of different kinds are
// not compared by way of the conversion each of them has to Handle. The price is that comparing a
// typed handle with a plain one casts, which is the rarer thing to want.
//
// __is_base_of rather than std::is_base_of_v because a program includes this and does not get
// libc++; the builtin is what that trait is written in terms of anyway.
template <typename T>
  requires __is_base_of
(Handle, T) constexpr bool operator==(T lhs, T rhs) {
  return static_cast<uint64_t>(lhs) == static_cast<uint64_t>(rhs);
}

// Nothing hands one of these out yet. They are here because the kind of object a handle names is
// known where the handle is written down, and a call that takes the wrong kind should not compile.
using ProcessHandle = TypedHandle<struct ProcessTag>;
using ThreadHandle = TypedHandle<struct ThreadTag>;
} // namespace desktop

namespace desktop::base {

// Releases a handle, dropping the reference it holds on the object it names; the object is
// destroyed if that was the last one. A handle that names nothing -- already closed, or whose slot
// has since been reused -- is -kSystemCallErrorBadFile rather than a silent success.
//
// Handle rather than one of the typed handles: closing is what every kind has in common, and a
// typed handle converts.
SystemCall long handleClose(Handle value);
} // namespace desktop::base
