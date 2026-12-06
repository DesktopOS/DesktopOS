/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   User page tables
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/tlb.h>
#include <boost/core/noncopyable.hpp>
#include <desktop/types.h>

namespace desktop::kernel {

// An address space's page tables: the top-level table, and the tag that tells the translations
// processors have cached from them apart from every other address space's. What loads an address
// space or invalidates its translations takes this; what only reads or fills in entries takes the
// root. See kernel/memory/memory.md#address-space-tags.
struct UserTables : private boost::noncopyable {
  UserTables(physaddr_t root, bool system) : root(root), tag(system) {}

  // Physical address of the top-level table.
  const physaddr_t root;

  TranslationTag tag;
};
} // namespace desktop::kernel
