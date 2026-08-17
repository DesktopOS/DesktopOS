/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Errors and exceptions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <desktop/export.h>
#include <desktop/types.h>
#include <exception>

// The system call boundary read the other way round.
//
// A handler in the kernel throws, and kernel/syscall/error.cpp turns whatever escaped into the
// errno the call returns, because user mode has no unwinder to hand an exception to. What arrives
// here is therefore a number, and everything in <base/object.h> and the object headers beside it is
// written as though the throw had crossed: the number becomes the exception the handler would have
// raised, and a call that has something to say returns it rather than writing through a pointer.
//
// Both conventions stay. The system call wrappers in base/system/ return SystemCallError and are
// what the C library and anything without an unwinder are built on; this is the layer a C++ program
// should reach for. Which one a given piece of code uses is a choice about how it wants to report,
// not about what it can reach.
namespace desktop::base {

// Throws the exception belonging to `error`, which must not be kSuccess -- a success has no
// exception to raise and is InvalidParameterException, which is what asking this question of one
// is.
//
// The mapping is the ladder in kernel/syscall/error.cpp read backwards. It is not one to one: the
// kernel collapses three kinds of bad request onto kInvalid and two kinds of malformed image onto
// kBadFormat, so this picks the one of each that a system call is most likely to have meant.
// Anything the enumeration does not name is UnexpectedException, which is also what kUnexpected is.
[[noreturn]] Export void raise(SystemCallError error);

// Raises `error` unless it is kSuccess, and the whole of what the wrappers are.
//
// Inline so that the success path is a compare and a not-taken branch, leaving the object headers
// as thin over the system calls as the error-code interface they sit on.
inline void check(SystemCallError error) {
  if (error != SystemCallError::kSuccess) {
    raise(error);
  }
}

// The kernel's errorOf on this side of the trap: the code an exception stands for.
//
// It is what a catch site reports when it has to answer in the error-code convention -- an RPC
// handler filling in a reply's status, or a C library entry point setting errno -- and what makes
// the round trip through raise() readable. An exception this does not recognise is kUnexpected,
// exactly as it is in the kernel.
Export SystemCallError errorOf(const std::exception &thrown);
} // namespace desktop::base
