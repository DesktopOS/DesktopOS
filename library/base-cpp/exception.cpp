/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Exception support
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/log.h>
#include <desktop/types.h>
#include <exception>
#include <stdlib.h>

// User-runtime definitions of the shared exceptions in <desktop/types.h>.
// Keep messages consistent with kernel/runtime/exception.cpp; the two runtimes
// cannot share these object definitions.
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

namespace desktop::base {
namespace {

// What an escaping exception says before the program ends.
//
// libc++'s own handler writes to stderr, which for a service is a stream nobody is reading and for
// a program under a terminal is a line the screen loses to the next repaint. A program ending for
// a reason it never said is the hardest kind of failure to place, so the reason goes in the log
// with everything else the program says about itself.
//
// Reached from anywhere, including from a coroutine with no awaiting caller -- see the executor's
// unhandled_exception in <base/executor.h>.
[[noreturn]] void reportAndAbort() {
  if (auto pending = std::current_exception()) {
    try {
      std::rethrow_exception(pending);
    } catch (const std::exception &thrown) {
      logFatal("Ended by an unhandled exception: %s.", thrown.what());
    } catch (...) {
      logFatal("Ended by an unhandled exception of no known type.");
    }
  } else {
    logFatal("Ended by std::terminate with no exception in flight.");
  }

  abort();
}

// Installed before the program's own code runs, which is the arrangement log.cpp and files.cpp
// beside it use to fill in a pointer at the same point.
struct Install {
  Install() noexcept { std::set_terminate(reportAndAbort); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::base
