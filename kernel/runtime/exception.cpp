/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception and status support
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

Status exceptionToStatus(std::exception *e) {
  if (dynamic_cast<AlreadyExistsException *>(e)) {
    return Status::kAlreadyExists;
  }
  if (dynamic_cast<IncorrectTypeException *>(e)) {
    return Status::kIncorrectType;
  }
  if (dynamic_cast<InvalidFormatException *>(e)) {
    return Status::kInvalidFormat;
  }
  if (dynamic_cast<InvalidParameterException *>(e)) {
    return Status::kInvalidParameter;
  }
  if (dynamic_cast<NotADirectoryException *>(e)) {
    return Status::kNotADirectory;
  }
  if (dynamic_cast<NotFoundException *>(e)) {
    return Status::kNotFound;
  }
  if (dynamic_cast<NotImplementedException *>(e)) {
    return Status::kNotImplemented;
  }
  if (dynamic_cast<OutOfBoundsException *>(e)) {
    return Status::kOutOfBounds;
  }
  if (dynamic_cast<OutOfMemoryException *>(e)) {
    return Status::kOutOfMemory;
  }
  if (dynamic_cast<UnresolvedSymbolException *>(e)) {
    return Status::kUnresolvedSymbol;
  }

  return Status::kUnexpected;
}
} // namespace desktop
