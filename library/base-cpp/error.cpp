/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Errors and exceptions
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/error.h>
#include <desktop/types.h>
#include <exception>
#include <new>

// Maps kernel error codes to user space exceptions and back; the counterpart of
// kernel/syscall/error.cpp. Keeping the mapping in one function lets the object wrappers be a
// check() around each system call.
namespace desktop::base {

void raise(SystemCallError error) {
  switch (error) {
  case SystemCallError::kNotFound:
    throw NotFoundException();

  case SystemCallError::kBadFormat:
    // The kernel returns this both for a malformed image and for one with an unresolved symbol.
    // Only the first is actionable by a caller, so that is what the errno maps to.
    throw InvalidFormatException();

  case SystemCallError::kBadFile:
    throw BadHandleException();

  case SystemCallError::kNotReady:
    throw NotReadyException();

  case SystemCallError::kNoMemory:
    // Not std::bad_alloc, although the kernel maps that to the same errno. OutOfMemoryException
    // means the kernel could not satisfy a request; std::bad_alloc means this process's operator
    // new failed, and a catch site may want to distinguish them.
    throw OutOfMemoryException();

  case SystemCallError::kFault:
    throw AccessViolationException();

  case SystemCallError::kAccessDenied:
    throw AccessDeniedException();

  case SystemCallError::kAlready:
    throw AlreadyException();

  case SystemCallError::kBufferTooSmall:
    throw BufferTooSmallException();

  case SystemCallError::kBusy:
    throw BusyException();

  case SystemCallError::kPeerClosed:
    throw PeerClosedException();

  case SystemCallError::kExists:
    throw AlreadyExistsException();

  case SystemCallError::kInvalid:
    // The kernel returns kInvalid for a bad argument, an operation that makes no sense on its
    // target, and division by zero. A system call almost always means the first.
    throw InvalidParameterException();

  case SystemCallError::kOutOfBounds:
    throw OutOfBoundsException();

  case SystemCallError::kIllegalSequence:
    // Ill-formed text is an invalid argument; the exception does not carry which kind, so it comes
    // back from errorOf() as kInvalid.
    throw InvalidParameterException();

  case SystemCallError::kDeadlock:
    throw ReentrancyException();

  case SystemCallError::kNoCall:
    throw NotImplementedException();

  case SystemCallError::kTimedOut:
    throw TimedOutException();

  case SystemCallError::kCanceled:
    throw CanceledException();

  case SystemCallError::kSuccess:
    // Success is not an error. Reaching here is a caller bug, and throwing something that would be
    // caught as a failed call would hide it.
    throw InvalidParameterException();

  case SystemCallError::kUnexpected:
  default:
    // kUnexpected, and any errno the enumeration does not name, which the cast in base::write can
    // produce since the C library's errno range is wider than the kernel's.
    throw UnexpectedException();
  }
}

SystemCallError errorOf(const std::exception &thrown) {
  auto *exception = &thrown;

  // dynamic_cast, as in the kernel: the errno a failure maps to is decided at the system call
  // boundary, and a virtual function would put that decision in common-include.
  //
  // Ordered so raise()'s exceptions come first, since round-tripping through it is the common case.
  if (dynamic_cast<const NotFoundException *>(exception)) {
    return SystemCallError::kNotFound;
  }
  if (dynamic_cast<const BadHandleException *>(exception)) {
    return SystemCallError::kBadFile;
  }
  if (dynamic_cast<const NotReadyException *>(exception)) {
    return SystemCallError::kNotReady;
  }
  if (dynamic_cast<const OutOfMemoryException *>(exception)) {
    return SystemCallError::kNoMemory;
  }
  if (dynamic_cast<const AccessViolationException *>(exception)) {
    return SystemCallError::kFault;
  }
  if (dynamic_cast<const AccessDeniedException *>(exception)) {
    return SystemCallError::kAccessDenied;
  }
  if (dynamic_cast<const AlreadyException *>(exception)) {
    return SystemCallError::kAlready;
  }
  if (dynamic_cast<const BufferTooSmallException *>(exception)) {
    return SystemCallError::kBufferTooSmall;
  }
  if (dynamic_cast<const BusyException *>(exception)) {
    return SystemCallError::kBusy;
  }
  if (dynamic_cast<const PeerClosedException *>(exception)) {
    return SystemCallError::kPeerClosed;
  }
  if (dynamic_cast<const AlreadyExistsException *>(exception)) {
    return SystemCallError::kExists;
  }
  if (dynamic_cast<const InvalidParameterException *>(exception)) {
    return SystemCallError::kInvalid;
  }
  if (dynamic_cast<const OutOfBoundsException *>(exception)) {
    return SystemCallError::kOutOfBounds;
  }
  if (dynamic_cast<const ReentrancyException *>(exception)) {
    return SystemCallError::kDeadlock;
  }
  if (dynamic_cast<const NotImplementedException *>(exception)) {
    return SystemCallError::kNoCall;
  }
  if (dynamic_cast<const TimedOutException *>(exception)) {
    return SystemCallError::kTimedOut;
  }
  if (dynamic_cast<const CanceledException *>(exception)) {
    return SystemCallError::kCanceled;
  }

  // The rest of the hierarchy, which raise() does not produce but a program may throw itself. The
  // kernel maps each of these to the same errno.
  if (dynamic_cast<const InvalidFormatException *>(exception)) {
    return SystemCallError::kBadFormat;
  }
  if (dynamic_cast<const UnresolvedSymbolException *>(exception)) {
    return SystemCallError::kBadFormat;
  }
  if (dynamic_cast<const InvalidOperationException *>(exception)) {
    return SystemCallError::kInvalid;
  }
  if (dynamic_cast<const DivideByZeroException *>(exception)) {
    return SystemCallError::kInvalid;
  }

  // std::bad_alloc, as in the kernel: operator new and every container raise it, so it can reach a
  // catch site that never mentions it.
  if (dynamic_cast<const std::bad_alloc *>(exception)) {
    return SystemCallError::kNoMemory;
  }

  return SystemCallError::kUnexpected;
}
} // namespace desktop::base
