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

// What a handle is allowed to be used for. A right belongs to the handle rather than to the object
// it names, so two handles to the same object need not permit the same things: handleDuplicate is
// how a holder makes a weaker name for something it has and passes that on in place of what it
// holds.
//
// The first two bits mean the same thing whatever kind of object a handle names. The rest are read
// against that kind, so one bit means one thing for a pageset and another for a process. Nothing is
// ambiguous about that: a handle of the wrong kind is refused before its rights are looked at, so
// the only meaning a bit can be read with is the one belonging to what the handle actually names.
enum class HandleRights : uint64_t {
  kNone = 0,

  // Whether handleDuplicate may make another name for what this names.
  kDuplicate = 1ull << 0,

  // Whether the handle may be given to another process. Nothing carries a handle across a process
  // boundary yet, so nothing asks this; it is here because it is the other half of what every kind
  // of handle has, and a kind-specific bit is numbered against both.
  kTransfer = 1ull << 1,

  // How memory reached through the handle may be touched. A pageset, a VMAR and an address space
  // each carry these, and vmarMap asks the pageset and the VMAR both, so a mapping is never
  // stronger than the weaker of the two handles that placed it.
  kRead = 1ull << 2,
  kWrite = 1ull << 3,
  kExecute = 1ull << 4,

  // Whether more may be put into what the handle names: pages into a pageset, addresses and
  // mappings into a VMAR, reservations into an address space. Separate from kWrite because how
  // memory that is there may be touched and whether more of it may appear are different questions,
  // and a caller is often meant to be allowed one and not the other.
  kAlloc = 1ull << 5,

  // Process only: whether threadCreate may put a thread in it.
  kCreateThread = 1ull << 6,

  // Thread only: whether threadStart may run it.
  kStart = 1ull << 7
};

// Spelled out here rather than taken from the bitmask operators in desktop/types.h, which cost a
// program <type_traits> and <exception> to reach. This header is a declaration of the interface and
// costs stdint alone, which is what lets anything include it.
constexpr HandleRights operator|(HandleRights lhs, HandleRights rhs) {
  return static_cast<HandleRights>(static_cast<uint64_t>(lhs) | static_cast<uint64_t>(rhs));
}

constexpr HandleRights operator&(HandleRights lhs, HandleRights rhs) {
  return static_cast<HandleRights>(static_cast<uint64_t>(lhs) & static_cast<uint64_t>(rhs));
}

constexpr HandleRights operator~(HandleRights value) {
  return static_cast<HandleRights>(~static_cast<uint64_t>(value));
}

// Whether every right in `required` is one `held` has. All of them rather than any, because a
// caller asking this is about to do something that needs each of the things it named.
constexpr bool hasRights(HandleRights held, HandleRights required) {
  return (held & required) == required;
}

// What each kind of handle carries when the call that creates the object hands out the first name
// for it. Everything a kind can permit, because the process that made a thing is the one that has
// it, and anything less is a narrowing that belongs to whoever hands the name on rather than to the
// call that made it.
constexpr HandleRights kAddressSpaceDefaultRights =
    HandleRights::kDuplicate | HandleRights::kTransfer | HandleRights::kRead |
    HandleRights::kWrite | HandleRights::kExecute | HandleRights::kAlloc;

constexpr HandleRights kPagesetDefaultRights = HandleRights::kDuplicate | HandleRights::kTransfer |
                                               HandleRights::kRead | HandleRights::kWrite |
                                               HandleRights::kExecute | HandleRights::kAlloc;

constexpr HandleRights kVmarDefaultRights = HandleRights::kDuplicate | HandleRights::kTransfer |
                                            HandleRights::kRead | HandleRights::kWrite |
                                            HandleRights::kExecute | HandleRights::kAlloc;

constexpr HandleRights kProcessDefaultRights =
    HandleRights::kDuplicate | HandleRights::kTransfer | HandleRights::kCreateThread;

constexpr HandleRights kThreadDefaultRights =
    HandleRights::kDuplicate | HandleRights::kTransfer | HandleRights::kStart;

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

// Makes another handle naming what `original` names, carrying `rights`.
//
// The original must have kDuplicate, and `rights` must be rights the original has: a handle cannot
// be the source of one stronger than itself, which is what makes narrowing the only direction
// rights travel and lets a holder hand on less than it has. Asking for exactly what the original
// carries is an ordinary duplicate and is allowed; asking for anything it does not carry is
// kAccess.
//
// The two handles are independent names for one object. Closing either leaves the other, and the
// object goes when the last of them does.
SystemCall SystemCallError handleDuplicate(Handle original, HandleRights rights, Handle *duplicate);
} // namespace desktop::base
