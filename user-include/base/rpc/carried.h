/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Handles carried by RPC messages
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <utility>

namespace desktop::base::rpc {

// A handle field of a generated request, response or service call context. `Owner` is the kind's
// owning wrapper, such as base::Channel, so whatever holds the field closes the handle unless it is
// sent or taken out first.
//
// The generated send() and reply() release the fields once the channel write has transferred them,
// and leave them owned when the write fails. Received fields, a handler's parameters and a
// response's results, are owned from the moment they are claimed, so code that ignores one closes
// it.
//
// It holds the owner rather than deriving from it, so the field converts to nothing: code using it
// says whether it borrows the handle (handle()) or takes it (take(), or release() for a bare
// handle). A conversion to the handle, or to the kind's reference type, would let a second owner be
// built from a handle this still closes.
template <typename Owner> class Carried {
public:
  using HandleType = typename Owner::HandleType;

  Carried() = default;

  // Implicit, so a field is set by moving an owner into it.
  Carried(Owner &&owner) noexcept : owner_(std::move(owner)) {}

  Carried &operator=(Owner &&owner) noexcept {
    owner_ = std::move(owner);
    return *this;
  }

  Carried(Carried &&) noexcept = default;
  Carried &operator=(Carried &&) noexcept = default;

  bool valid() const { return owner_.valid(); }

  // The handle, still owned here.
  HandleType handle() const { return owner_.handle(); }

  // Ownership, leaving this empty.
  Owner take() { return std::move(owner_); }

  // The bare handle, leaving this empty, for something that takes ownership of one.
  HandleType release() { return owner_.release(); }

private:
  Owner owner_;
};
} // namespace desktop::base::rpc
