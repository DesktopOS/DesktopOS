/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Errors and exceptions
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/systemcall.h>
#include <desktop/export.h>
#include <desktop/types.h>
#include <exception>

// The system call boundary in the other direction.
//
// Kernel handlers throw, and kernel/syscall/error.cpp converts the escaping exception into the
// errno the call returns, since exceptions cannot cross into user mode. The object wrappers in
// <base/object.h> and related headers convert the number back into the exception the handler would
// have thrown, and return results directly instead of through out parameters.
//
// Both conventions remain: the base/system/ wrappers return SystemCallError and underpin the C
// library and code without an unwinder; this layer is for C++ programs. Which to use is a choice of
// error reporting style, not of capability.
namespace desktop::base {

// Throws the exception for `error`, which must not be kSuccess (passing success throws
// InvalidParameterException).
//
// The inverse of kernel/syscall/error.cpp's mapping, which is not one-to-one: the kernel maps three
// kinds of bad request to kInvalid and two kinds of malformed image to kBadFormat, so this picks
// the most likely of each. Unnamed values, and kUnexpected, become UnexpectedException.
[[noreturn]] Export void raise(SystemCallError error);

// Throws unless `error` is kSuccess; this is essentially all the wrappers do.
//
// Inline so the success path is a compare and an untaken branch, keeping the object wrappers as
// thin as the error-code interface.
inline void check(SystemCallError error) {
  if (error != SystemCallError::kSuccess) {
    raise(error);
  }
}

// The user-space counterpart of the kernel's errorOf: the code for an exception.
//
// For catch sites that must report an error code, such as an RPC handler setting a reply status or
// a C library entry point setting errno. Unrecognized exceptions map to kUnexpected, as in the
// kernel.
Export SystemCallError errorOf(const std::exception &thrown);
} // namespace desktop::base
