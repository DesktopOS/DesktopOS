/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop C++ Base Library
 **********************************************************/
#include <desktop/types.h>

// User space's copy of what kernel/runtime/exception.cpp defines for the kernel. The declarations
// are shared, in common-include/desktop/types.h, so that a failure is spelled the same on both
// sides of a system call; the definitions cannot be, because the two sides share no object and no
// C++ runtime -- the kernel's libc++ is built against llvm-libc and user space's against mlibc.
//
// It is the same deliberate duplication as the errno values restated in base/system/systemcall.h,
// and it has the same rule: a string changed here is changed there.
//
// The five the kernel does not throw are defined here as well. What a call returns is not always
// what a handler threw -- most return an errno directly -- so user space raises kinds the kernel
// has no throw site for, and the kernel defines them so that acquiring one costs nothing but the
// throw.
namespace desktop {

const char *AccessViolationException::what() const throw() {
  return "An invalid memory access was attempted";
}

const char *AlreadyExistsException::what() const throw() {
  return "The specified object already exists";
}

const char *BadHandleException::what() const throw() {
  return "The handle does not name an object of the expected kind";
}

const char *CanceledException::what() const throw() {
  return "The operation was cancelled before it was answered";
}

const char *DivideByZeroException::what() const throw() { return "Division by zero"; }

const char *InvalidFormatException::what() const throw() { return "The format is invalid"; }

const char *InvalidOperationException::what() const throw() {
  return "An invalid operation was attempted";
}

const char *InvalidParameterException::what() const throw() {
  return "One or more parameters was invalid";
}

const char *NotFoundException::what() const throw() {
  return "The specified object does not exist";
}

const char *NotImplementedException::what() const throw() {
  return "The specified operation is not implemented";
}

const char *NotReadyException::what() const throw() {
  return "The specified operation cannot yet be performed";
}

const char *ReentrancyException::what() const throw() {
  return "An attempt was made to enter a non-reentrant lock reentrantly";
}

const char *OutOfBoundsException::what() const throw() { return "The request was out of bounds"; }

const char *OutOfMemoryException::what() const throw() {
  return "There was no memory available to satisfy the request";
}

const char *TimedOutException::what() const throw() {
  return "The operation did not complete within the time it was given";
}

const char *UnexpectedException::what() const throw() {
  return "The operation failed in an unexpected way";
}

const char *UnresolvedSymbolException::what() const throw() {
  return "The referenced symbol was not found";
}
} // namespace desktop
