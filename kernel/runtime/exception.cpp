/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop Runtime Library
 **********************************************************/
#include <desktop/types.h>

namespace desktop {

const char *AccessViolationException::what() const throw() {
  return "An invalid memory access was attempted";
}

const char *AlreadyExistsException::what() const throw() {
  return "The specified object already exists";
}

const char *DivideByZeroException::what() const throw() { return "Division by zero"; }

const char *IncorrectTypeException::what() const throw() {
  return "The specified type is incorrect";
}

const char *InvalidFormatException::what() const throw() { return "The format is invalid"; }

const char *InvalidOperationException::what() const throw() {
  return "An invalid operation was attempted";
}

const char *InvalidParameterException::what() const throw() {
  return "One or more parameters was invalid";
}

const char *NotADirectoryException::what() const throw() {
  return "The specified object is not a directory";
}

const char *NotFoundException::what() const throw() { return "The specified object was not found"; }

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

const char *UnresolvedSymbolException::what() const throw() {
  return "The referenced symbol was not found";
}
} // namespace desktop
