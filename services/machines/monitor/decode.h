/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The instructions a guest uses on device registers
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace desktop::machines::monitor {

// The general registers, in the order the instruction set numbers them: rax, rcx, rdx, rbx, rsp,
// rbp, rsi, rdi, then r8 to r15.
struct Registers {
  uint64_t *numbered[16];
};

// A move between a register, or an immediate value, and a device's register: the forms Linux's
// readb to writeq compile to, with their prefixes. Nothing else touches a device here.
struct Access {
  bool write = false;

  // The bytes moved: 1, 2, 4 or 8.
  uint8_t size = 0;

  // The instruction's length.
  uint8_t length = 0;

  // What a write writes.
  uint64_t value = 0;

  // Where a read's value goes: the register's number, whether it is the second byte of rax, rcx,
  // rdx or rbx, and for movzx the size it is widened to.
  uint8_t target = 0;
  bool highByte = false;
  uint8_t widened = 0;
};

// Decodes the `available` bytes at `code` as one of those moves, reading a write's value from
// `registers`. False for any other instruction, or one longer than `available`.
bool decode(const uint8_t *code, size_t available, const Registers &registers, Access &access);

// Puts a read's `value` where the instruction would have.
void complete(const Access &access, uint64_t value, const Registers &registers);
} // namespace desktop::machines::monitor
