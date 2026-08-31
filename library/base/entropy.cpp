/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Entropy operation installation
 *   Desktop Base Library
 **********************************************************/
#include <base/entropy.h>

namespace desktop::base {
namespace {
const EntropyOperations *Installed = nullptr;
} // namespace

void setEntropyOperations(const EntropyOperations *operations) { Installed = operations; }

const EntropyOperations *entropyOperations() { return Installed; }
} // namespace desktop::base
