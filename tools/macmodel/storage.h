/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the SSD
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The laptop's SSD: an NVMe controller that is a coprocessor's, the mailbox that coprocessor is
// spoken to through, and the filter that says which memory it may reach. The disk is an image in
// the Mac's memory. README.md says what is checked.
namespace desktop::macmodel {
// Where the disk is, or a size of zero for a machine without one, and the blocks of it that may be
// written.
struct Disk {
  uint64_t address;
  uint64_t size;
  uint64_t firstWritable;
  uint64_t writable;
};
void setDisk(const Disk &disk, uint64_t memoryStart, uint64_t memorySize);

// Whether a register is one of these devices'. A mailbox's messages are read and written 64 bits at
// a time, and everything else 32.
bool isStorage(uint64_t address);
uint64_t readStorage(uint64_t address, bool wide);
void writeStorage(uint64_t address, uint64_t value, bool wide);

// What its power domain's reset does.
void resetStorage();
} // namespace desktop::macmodel
