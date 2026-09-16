/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   I/O ports
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/error.h>
#include <base/system/ioport.h>
#include <stdint.h>

namespace desktop::base {

// Opens `count` ports from `base` for this process, for good. What it costs to hold is described
// with the system call in <base/system/ioport.h>; what it is for is drivers of the legacy devices
// a PC still describes in its ACPI namespace, which are reachable no other way.
inline void grantIoPorts(SystemHandle system, uint32_t base, uint32_t count) {
  check(ioPortsGrant(system, base, count));
}

// The instructions themselves. Executing one against a port this process was not granted raises a
// general protection fault, which ends the thread the way any other fault does -- the permission is
// the processor's own and there is nothing here to check it again.
//
// x86-64 only. Nothing declares these on aarch64, so a driver that would use one does not build
// there, which is the intent: such a driver is a driver for a machine that has an I/O space.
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
