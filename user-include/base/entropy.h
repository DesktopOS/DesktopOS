/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Entropy, as the C library needs it
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <stddef.h>

namespace desktop::base {

// Installed above the RPC stack for the same reason FileOperations is: mlibc is part of libbase
// and cannot itself open a service, while a program linked with the client source can. The return
// value is zero or an errno and success means the entire buffer was filled.
struct EntropyOperations {
  int (*get)(void *buffer, size_t length);
};

Export void setEntropyOperations(const EntropyOperations *operations);
Export const EntropyOperations *entropyOperations();
} // namespace desktop::base
