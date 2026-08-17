/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Errors and exceptions
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/error.h>
#include <desktop/types.h>
#include <exception>
#include <new>

// The one place user space's exceptions and the kernel's error codes meet, and the mirror of
// kernel/syscall/error.cpp. Keeping it a single function rather than a throw at each call site is
// what lets the object wrappers be a check() around a system call, and what makes the choice of
// exception for a given errno readable in one place.
namespace desktop::base {

void raise(SystemCallError error) {
  switch (error) {
  case SystemCallError::kNotFound:
    throw NotFoundException();

  case SystemCallError::kBadFormat:
    // The kernel raises this for a malformed image and for one naming a symbol it could not
    // resolve. Only the first is a shape a caller can do anything about, so it is the one an errno
    // on its own becomes.
    throw InvalidFormatException();

  case SystemCallError::kBadFile:
    throw BadHandleException();

  case SystemCallError::kNotReady:
    throw NotReadyException();

  case SystemCallError::kNoMemory:
    // Not std::bad_alloc, though the kernel answers that with the same errno. What failed is a
    // request the kernel could not satisfy, which is what OutOfMemoryException says; std::bad_alloc
    // is what this process's own operator new says, and a catch site is entitled to tell them
    // apart.
    throw OutOfMemoryException();

  case SystemCallError::kAccess:
    throw AccessViolationException();

  case SystemCallError::kExists:
    throw AlreadyExistsException();

  case SystemCallError::kInvalid:
    // The kernel reaches kInvalid from a bad argument, an operation that makes no sense on what it
    // was given, and a zero divisor. A system call produces the first far more often than either of
    // the others, so that is what an errno arriving alone is read as.
    throw InvalidParameterException();

  case SystemCallError::kOutOfBounds:
    throw OutOfBoundsException();

  case SystemCallError::kDeadlock:
    throw ReentrancyException();

  case SystemCallError::kNoCall:
    throw NotImplementedException();

  case SystemCallError::kTimedOut:
    throw TimedOutException();

  case SystemCallError::kCanceled:
    throw CanceledException();

  case SystemCallError::kSuccess:
    // Nothing failed, so there is nothing to raise. Reaching here is a caller asking the wrong
    // question rather than a call that went wrong, and saying so is better than throwing something
    // that would be caught as though the call had failed.
    throw InvalidParameterException();

  case SystemCallError::kUnexpected:
  default:
    // kUnexpected, and every errno the enumeration does not name -- which the cast in
    // base::write can produce, the C library's errno being wider than what the kernel returns.
    throw UnexpectedException();
  }
}

SystemCallError errorOf(const std::exception &thrown) {
  auto *exception = &thrown;

  // dynamic_cast for the reason the kernel uses one: which errno a failure becomes is a decision
  // belonging to the system call boundary, and a virtual would put it in common-include where
  // nothing else needs it.
  //
  // Ordered so that raise()'s choices come first, since a round trip through it is what most
  // callers of this are completing.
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
    return SystemCallError::kAccess;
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

  // The rest of the hierarchy, which raise() does not produce but a program throwing on its own
  // behalf may. The kernel answers each of these with the same errno.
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

  // std::bad_alloc for the reason the kernel names it: operator new raises it, and so does anything
  // built out of a container, so it reaches a catch site that never mentioned it.
  if (dynamic_cast<const std::bad_alloc *>(exception)) {
    return SystemCallError::kNoMemory;
  }

  return SystemCallError::kUnexpected;
}
} // namespace desktop::base
