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
  // closed or never opened, and that is SystemCallError::kBadFile from the call given it.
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

// The kind of object a handle names is known where the handle is written down, so a call that takes
// the wrong kind does not compile.
using AddressSpaceHandle = TypedHandle<struct AddressSpaceTag>;
using PagesetHandle = TypedHandle<struct PagesetTag>;
using ProcessHandle = TypedHandle<struct ProcessTag>;
using ThreadHandle = TypedHandle<struct ThreadTag>;
using VmarHandle = TypedHandle<struct VmarTag>;
} // namespace desktop

namespace desktop::base {

// Releases a handle, dropping the reference it holds on the object it names; the object is
// destroyed if that was the last one. A handle that names nothing -- already closed, or whose slot
// has since been reused -- is kBadFile rather than a silent success.
SystemCall SystemCallError handleClose(Handle value);

// Duplicates a handle to an object with new access rights.
//
// The specified rights must be a strict subset of the original handle's rights. The original handle
// must have the kDuplicate right in order to perform this action.
// SystemCall SystemCallError handleDuplicate(Handle original, long rights, Handle *duplicate);
} // namespace desktop::base
