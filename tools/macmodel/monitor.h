/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

// What the parts of the monitor share. See README.md.
namespace desktop::macmodel {
#define READ_REGISTER(name)                                                                        \
  ({                                                                                               \
    uint64_t value;                                                                                \
    asm volatile("mrs %0, " name : "=r"(value));                                                   \
    value;                                                                                         \
  })
#define WRITE_REGISTER(name, value)                                                                \
  asm volatile("msr " name ", %0" ::"r"(static_cast<uint64_t>(value)) : "memory")

class Lock {
public:
  void take() {
    while (__atomic_exchange_n(&held_, 1u, __ATOMIC_ACQUIRE)) {
    }
  }
  void drop() { __atomic_store_n(&held_, 0u, __ATOMIC_RELEASE); }

private:
  uint32_t held_ = 0;
};

struct Region {
  explicit Region(Lock &lock) : lock(lock) { lock.take(); }
  ~Region() { lock.drop(); }
  Lock &lock;
};

// The kernel did something the Mac would not have let it, or this does not model. tools/run.py
// reads the line as a panic's.
[[noreturn]] void fail(const char *what, uint64_t value);

// Sets the level of one of the Mac's wired lines that the board has no counterpart for.
void setLine(uint32_t line, bool raised);
} // namespace desktop::macmodel
