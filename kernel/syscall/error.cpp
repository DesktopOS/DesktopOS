/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   System call error reporting
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <kernel/syscall.h>
#include <new>

// Maps kernel exceptions to user-mode error codes. A table rather than translation at each throw
// site, so handlers are written like the rest of the kernel and each errno choice is made once, in
// one place.
namespace desktop::kernel::syscall {

SystemCallError errorOf(const std::exception &e) {
  auto *exception = &e;

  // dynamic_cast rather than a virtual on the exceptions: the exception types are shared desktop::
  // types, while the errno mapping belongs to the system call boundary alone, and a virtual would
  // put it in common-include.
  if (dynamic_cast<const AccessViolationException *>(exception)) {
    return SystemCallError::kFault;
  }
  if (dynamic_cast<const AccessDeniedException *>(exception)) {
    return SystemCallError::kAccessDenied;
  }
  if (dynamic_cast<const AlreadyException *>(exception)) {
    return SystemCallError::kAlready;
  }
  if (dynamic_cast<const BadHandleException *>(exception)) {
    return SystemCallError::kBadFile;
  }
  if (dynamic_cast<const BufferTooSmallException *>(exception)) {
    return SystemCallError::kBufferTooSmall;
  }
  if (dynamic_cast<const BusyException *>(exception)) {
    return SystemCallError::kBusy;
  }
  if (dynamic_cast<const CanceledException *>(exception)) {
    return SystemCallError::kCanceled;
  }
  if (dynamic_cast<const AlreadyExistsException *>(exception)) {
    return SystemCallError::kExists;
  }

  // Both mean the kernel could not load something: malformed bytes or a missing symbol. ENOEXEC
  // covers both.
  if (dynamic_cast<const InvalidFormatException *>(exception)) {
    return SystemCallError::kBadFormat;
  }
  if (dynamic_cast<const UnresolvedSymbolException *>(exception)) {
    return SystemCallError::kBadFormat;
  }

  // Forms of "the request was wrong": a bad argument, an operation that makes no sense on its
  // target, and a zero where zero is not allowed.
  if (dynamic_cast<const InvalidParameterException *>(exception)) {
    return SystemCallError::kInvalid;
  }
  if (dynamic_cast<const InvalidOperationException *>(exception)) {
    return SystemCallError::kInvalid;
  }
  if (dynamic_cast<const DivideByZeroException *>(exception)) {
    return SystemCallError::kInvalid;
  }

  if (dynamic_cast<const NotFoundException *>(exception)) {
    return SystemCallError::kNotFound;
  }
  if (dynamic_cast<const NotImplementedException *>(exception)) {
    return SystemCallError::kNoCall;
  }
  if (dynamic_cast<const NotReadyException *>(exception)) {
    return SystemCallError::kNotReady;
  }
  if (dynamic_cast<const ReentrancyException *>(exception)) {
    return SystemCallError::kDeadlock;
  }
  if (dynamic_cast<const OutOfBoundsException *>(exception)) {
    return SystemCallError::kOutOfBounds;
  }
  if (dynamic_cast<const OutOfMemoryException *>(exception)) {
    return SystemCallError::kNoMemory;
  }
  if (dynamic_cast<const PeerClosedException *>(exception)) {
    return SystemCallError::kPeerClosed;
  }
  if (dynamic_cast<const TimedOutException *>(exception)) {
    return SystemCallError::kTimedOut;
  }

  // std::bad_alloc is not a desktop:: exception but can come from anywhere: operator new throws it,
  // as does any kernel container (HandleTable included), so a handler can produce it without naming
  // it.
  if (dynamic_cast<const std::bad_alloc *>(exception)) {
    return SystemCallError::kNoMemory;
  }

  return SystemCallError::kUnexpected;
}
} // namespace desktop::kernel::syscall
