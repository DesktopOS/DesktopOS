/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The registers the GuC captures at a hang
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

// What the GuC records of an engine before it resets it (xe_guc_capture.c): the driver gives it
// lists of registers in the ADS, and at a hang it writes their values into its log's state
// capture buffer and says so (STATE_CAPTURE_NOTIFICATION), before it reports the context reset.
namespace desktop::intel_gpu::capture {

// The lists' types (guc_state_capture_type), and the classes the GuC groups engines in
// (guc_capture_list_class_type).
inline constexpr unsigned kTypeGlobal = 0;
inline constexpr unsigned kTypeClass = 1;
inline constexpr unsigned kTypeInstance = 2;
inline constexpr unsigned kTypes = 3;
inline constexpr unsigned kClassRenderCompute = 0;
inline constexpr unsigned kClassVideo = 1;
inline constexpr unsigned kClassVideoEnhance = 2;
inline constexpr unsigned kClassBlitter = 3;
inline constexpr unsigned kClassGscOther = 4;
inline constexpr unsigned kClassPaging = 5;
inline constexpr unsigned kClasses = 6;

// The capture class of an engine class (gt::kClass*).
unsigned captureClass(unsigned engineClass);

// A register a list names: its offset, from the engine's base in an instance list, and its name.
// A 64-bit register is two entries, its low half unnamed and then its high half with the name.
struct Register {
  uint32_t offset;
  const char *name;
  enum class Part { kWhole, kLow, kHigh } part = Part::kWhole;
};

// The registers xe captures on graphics 30 (xe_hpg_lists, without the steered INSTDONE copies it
// adds for each DSS): the forcewake state, each engine's ring, batch and error registers, RCU_MODE
// for render and compute, and SFC_DONE for video enhancement. Empty where xe has no list.
std::span<const Register> list(unsigned type, unsigned captureClass);

// `registers` as the ADS takes a list (guc_debug_capture_list): a header with their count, then a
// guc_mmio_reg for each, its value a marker the GuC overwrites.
std::vector<uint32_t> encode(std::span<const Register> registers);

// One capture the GuC wrote: its list type, class and engine instance, for an instance capture the
// context it reset (its GuC ID and LRCA), and each register's offset and value.
struct Captured {
  unsigned type = 0;
  unsigned captureClass = 0;
  unsigned instance = 0;
  uint32_t gucId = 0;
  uint32_t lrca = 0;
  std::vector<std::pair<uint32_t, uint32_t>> values;
};

// One reset's captures: the global registers, then each engine class's and each instance's that
// the reset touched. Partial where the GuC ran out of room.
struct Group {
  bool partial = false;
  std::vector<Captured> captures;
};

// The groups in the state capture buffer `ring` between byte offsets `read` and `write`, which wrap
// at its end, as guc_capture_extract_reglists reads them. Stops at the first that does not fit.
std::vector<Group> parse(std::span<const uint8_t> ring, uint32_t read, uint32_t write);

// The registers of `captured`, each named from its list, 64-bit ones whole: "ACTHD
// 0x000000000004a0c8, IPEHR 0x7a000004". Values of registers the list does not name are given by
// offset.
std::string describe(const Captured &captured);
} // namespace desktop::intel_gpu::capture
