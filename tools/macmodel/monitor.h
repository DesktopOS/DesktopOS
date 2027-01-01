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

// The console, and the machine starting again or turning off.
void print(const char *text);
[[noreturn]] void reset();
[[noreturn]] void turnOff();

// How long the board has been on.
uint64_t nanoseconds();

void copy(void *to, const void *from, uint64_t size);
void clear(void *from, uint64_t size);

// Stops the run unless a register of the mailbox at `mailbox` is accessed in its own size, which is
// 64 bits for a message and 32 for the rest.
void checkMailWidth(uint64_t address, uint64_t mailbox, bool wide);

// Sets the level of one of the Mac's wired lines that the board has no counterpart for.
void setLine(uint32_t line, bool raised);

// Raises one once, as a message interrupt does.
void raiseEdge(uint32_t line);
} // namespace desktop::macmodel
