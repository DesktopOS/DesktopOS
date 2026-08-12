/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <arch/pte.h>
#include <array>
#include <atomic>
#include <bitset>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/boot.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/lock.h>
#include <kernel/memory.h>
#include <kernel/runtime.h>
#include <sys/mman.h>

namespace desktop::kernel {
class PageDatabaseEntry : public boost::intrusive::slist_base_hook<>, private boost::noncopyable {
public:
  enum class Type { kReserved, kFree, kInUse };

  PageDatabaseEntry(enum Type type, Pte *mappingPte);
  Pte *mappingPte();
  physaddr_t physicalAddress();
  enum Type type();
  void type(enum Type type);

private:
  union {
    Pte *mappingPte_;
    enum Type type_ : 3;
  };
};

typedef boost::intrusive::slist<PageDatabaseEntry> PageList;

void freePool(void *address, size_t size);
PageDatabaseEntry *getPageEntry(physaddr_t address);

extern PageList freePageList;
extern PageDatabaseEntry *pageDatabase;
extern PageDatabaseEntry *pageDatabaseEnd;
} // namespace desktop::kernel
