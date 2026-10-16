/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Handles
 *   Desktop Base Library
 **********************************************************/
#pragma once

// handleClose needs no wrapper, so this includes the interface header rather than restating the
// declaration, which would drift from the one documenting the call. That header also defines
// desktop::Handle and the typed handles.
//
// It remains its own header so programs include <base/handle.h> alongside <base/files.h> and
// <base/process.h> without knowing which are wrappers. A call that later needs a wrapper (as write
// and exit did, going through the C library so buffered output and atexit handlers work) gets one
// here.
#include <base/system/handle.h>

namespace desktop::base {

// handleDuplicate with typed handles and rights. The system call takes an untyped handle and
// rights, since only numbers cross the boundary; programs should use this form.
//
// The rights are the handle kind's own enumeration, so requesting a process right on a pageset
// handle does not compile, and the duplicate has the same handle type.
//
// Inline because it is only casts around an existing call, and cannot fail in any way the call does
// not report.
template <typename Tag>
inline SystemCallError handleDuplicate(TypedHandle<Tag> original,
                                       typename RightsOf<Tag>::Type rights,
                                       TypedHandle<Tag> *duplicate) {
  Handle value;
  auto error = handleDuplicate(original, HandleRights(rights), &value);

  // Only written on success, so a failed call leaves the argument unchanged.
  if (error == SystemCallError::kSuccess) {
    *duplicate = TypedHandle<Tag>(static_cast<uint64_t>(value));
  }

  return error;
}

// handleReplace with typed handles and rights, as handleDuplicate above.
template <typename Tag>
inline SystemCallError handleReplace(TypedHandle<Tag> original, typename RightsOf<Tag>::Type rights,
                                     TypedHandle<Tag> *replaced) {
  Handle value;
  auto error = handleReplace(original, HandleRights(rights), &value);

  // Only written on success, so a failed call leaves the argument unchanged. `replaced` may be the
  // handle being replaced.
  if (error == SystemCallError::kSuccess) {
    *replaced = TypedHandle<Tag>(static_cast<uint64_t>(value));
  }

  return error;
}
} // namespace desktop::base
