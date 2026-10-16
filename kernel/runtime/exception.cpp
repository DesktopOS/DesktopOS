/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exception support
 *   Desktop Runtime Library
 **********************************************************/
#include <desktop/types.h>

// The kernel's half of what library/base-cpp/exception.cpp defines for user space, which is where
// the reason for there being two of them is written down.
namespace desktop {

const char *AccessViolationException::what() const throw() {
  return "An invalid memory access was attempted";
}

const char *AccessDeniedException::what() const throw() {
  return "The handle or caller lacks the right the operation needs";
}

const char *AlreadyException::what() const throw() {
  return "What the operation would undo has already happened";
}

const char *AlreadyExistsException::what() const throw() {
  return "The specified object already exists";
}

const char *BadHandleException::what() const throw() {
  return "The handle does not name an object of the expected kind";
}

const char *BufferTooSmallException::what() const throw() {
  return "The result does not fit the buffer given";
}

const char *BusyException::what() const throw() { return "The operation is already under way"; }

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

const char *PeerClosedException::what() const throw() { return "The other end has closed"; }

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
