/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   System call error reporting
 *   Desktop Kernel Core Component
 **********************************************************/
#include <base/system/systemcall.h>
#include <desktop/types.h>
#include <internal/syscall.h>
#include <new>

// The one place the kernel's exceptions and user mode's error codes meet. It is a table rather than
// a translation at each throw site so that a handler is written the way the rest of the kernel is
// written, and so that the choice of errno for a given failure is made once and can be read.
namespace desktop::kernel::syscall {

SystemCallError errorOf(const std::exception &e) {
  auto *exception = &e;

  // dynamic_cast rather than a virtual on the exceptions themselves. The exception types are
  // desktop:: and are thrown by drivers as well as the kernel, while which errno each becomes is a
  // decision belonging to the system call boundary and to nothing else; a virtual would put that
  // decision in common-include, where nothing else needs it.
  if (dynamic_cast<const AccessViolationException *>(exception)) {
    return SystemCallError::kAccess;
  }
  if (dynamic_cast<const AlreadyExistsException *>(exception)) {
    return SystemCallError::kExists;
  }

  // A handle naming an object of the wrong kind is a bad handle, which is what the caller passed
  // and what it can act on.
  if (dynamic_cast<const IncorrectTypeException *>(exception)) {
    return SystemCallError::kBadFile;
  }

  // Both are something the kernel was asked to load and could not, whether because the bytes were
  // malformed or because a symbol they named was missing. ENOEXEC covers each.
  if (dynamic_cast<const InvalidFormatException *>(exception)) {
    return SystemCallError::kBadFormat;
  }
  if (dynamic_cast<const UnresolvedSymbolException *>(exception)) {
    return SystemCallError::kBadFormat;
  }

  // The three shapes of "the request itself was wrong": a bad argument, an operation that makes no
  // sense on what it was given, and an argument that turned out to be zero where it could not be.
  if (dynamic_cast<const InvalidParameterException *>(exception)) {
    return SystemCallError::kInvalid;
  }
  if (dynamic_cast<const InvalidOperationException *>(exception)) {
    return SystemCallError::kInvalid;
  }
  if (dynamic_cast<const DivideByZeroException *>(exception)) {
    return SystemCallError::kInvalid;
  }

  if (dynamic_cast<const NotADirectoryException *>(exception)) {
    return SystemCallError::kNotADirectory;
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

  // std::bad_alloc is not one of the desktop:: exceptions and is thrown from everywhere: operator
  // new raises it, and so does anything the kernel builds out of a container, HandleTable among
  // them. A call reaching a handler that allocates can produce this without the handler naming it.
  if (dynamic_cast<const std::bad_alloc *>(exception)) {
    return SystemCallError::kNoMemory;
  }

  return SystemCallError::kUnexpected;
}
} // namespace desktop::kernel::syscall
