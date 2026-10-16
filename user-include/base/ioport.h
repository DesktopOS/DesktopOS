/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   I/O ports
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/error.h>
#include <base/system/ioport.h>
#include <stdint.h>

namespace desktop::base {

// Opens `count` ports from `base` for this process, permanently. See <base/system/ioport.h> for the
// details; this is for drivers of the legacy PC devices described in the ACPI namespace, which are
// not reachable any other way.
inline void grantIoPorts(SystemHandle system, uint32_t base, uint32_t count) {
  check(ioPortsGrant(system, base, count));
}

// The port instructions. Using a port this process was not granted raises #GP, which ends the
// thread like any other fault; the processor enforces the permission, so nothing here checks it.
//
// x86-64 only. They are not declared on aarch64, so drivers using them do not build there, which is
// intended.
#ifdef __x86_64__
inline uint8_t readPort8(uint16_t port) {
  uint8_t value;
  asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");
  return value;
}

inline uint16_t readPort16(uint16_t port) {
  uint16_t value;
  asm volatile("inw %1, %0" : "=a"(value) : "Nd"(port) : "memory");
  return value;
}

inline uint32_t readPort32(uint16_t port) {
  uint32_t value;
  asm volatile("inl %1, %0" : "=a"(value) : "Nd"(port) : "memory");
  return value;
}

inline void writePort8(uint16_t port, uint8_t value) {
  asm volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

inline void writePort16(uint16_t port, uint16_t value) {
  asm volatile("outw %0, %1" : : "a"(value), "Nd"(port) : "memory");
}

inline void writePort32(uint16_t port, uint32_t value) {
  asm volatile("outl %0, %1" : : "a"(value), "Nd"(port) : "memory");
}
#endif
} // namespace desktop::base
