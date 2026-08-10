/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handles
 *   Desktop Base Library
 **********************************************************/
#pragma once

// handleClose has nothing to add over the system call, so this forwards to the interface rather
// than restating the declaration: the generated stub is the definition, and a second copy here
// would be a comment free to drift from the one that describes the call. The forwarded header is
// also where desktop::Handle and the typed handles are defined, which a program needs to name one
// at all.
//
// It stays a header of its own so that a program includes <base/handle.h> alongside
// <base/console.h> and <base/process.h> without knowing which of the three are wrappers. A call
// that later earns a wrapper -- as write and exit have, both going through the C library so that
// buffered output and atexit handlers survive -- becomes one by changing this file.
#include <base/system/handle.h>

namespace desktop::base {

// handleDuplicate with the kinds put back on. The call underneath takes a Handle and a rights value
// with their kinds erased, because what crosses a system call is a pair of numbers; this is what a
// program should reach for, and the erased one is what the kernel is left holding.
//
// The rights are the enumeration belonging to the handle's own kind, so asking a pageset handle for
// a process's right does not compile, and the duplicate comes back as the same kind of handle
// rather than as something the caller has to cast.
//
// Inline rather than in the base library because the whole of it is a cast either side of a call
// that is already there. Nothing here can fail that the call does not report.
template <typename Tag>
inline SystemCallError handleDuplicate(TypedHandle<Tag> original,
                                       typename RightsOf<Tag>::Type rights,
                                       TypedHandle<Tag> *duplicate) {
  Handle value;
  auto error = handleDuplicate(original, HandleRights(rights), &value);

  // Only on success, so that a failed call leaves what it was given alone rather than clearing it.
  if (error == SystemCallError::kSuccess) {
    *duplicate = TypedHandle<Tag>(static_cast<uint64_t>(value));
  }

  return error;
}
} // namespace desktop::base
