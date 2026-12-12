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
// space, invalidates its translations or fills in its entries takes this; what only reads or clears
// entries takes the root. See kernel/memory/memory.md#address-space-tags.
struct UserTables : private boost::noncopyable {
  UserTables(physaddr_t root, bool system, bool guest = false)
      : root(root), guest(guest), tag(system) {}

  // Physical address of the top-level table.
  const physaddr_t root;

  // Whether these are a guest's physical memory (kernel/guests.md). On aarch64 their entries have
  // the format of the second stage of translation, and their tag is a VMID rather than an ASID.
  const bool guest;

  TranslationTag tag;
};
} // namespace desktop::kernel
