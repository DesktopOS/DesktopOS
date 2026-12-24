/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The panic record in the clock's alarm
 *   Desktop Kernel Core Component
 **********************************************************/
#include "panic_record.h"
#include "panic_variables.h"

#include <arch/port.h>
#include <cstdint>
#include <cstdio>
#include <kernel/power.h>
#include <kernel/processor.h>

// The PC keeps whether the last boot panicked in the real-time clock's alarm registers, which the
// clock's battery keeps through any reset. Memory is no use for it on a machine that scrambles or
// encrypts it with a key made at each boot, as the laptop's does.
//
// Each boot records itself as running without a panic, and a panic replaces that with what kind it
// was and which processor it was about. The record is a valid alarm time, 23:5k:pp with k the kind,
// plus five where a processor did not stop for the panic, and pp the processor, since EDK2's clock
// driver, which OVMF and the laptop's firmware are built on, rewrites an alarm that is off and
// holds no valid time at every boot. The alarm itself is never turned on. See
// kernel/watchdog.md#the-panic-record.
namespace desktop::kernel {
namespace {

constexpr uint16_t kIndex = 0x70;
constexpr uint16_t kData = 0x71;

constexpr uint8_t kSecondsAlarm = 0x01;
constexpr uint8_t kMinutesAlarm = 0x03;
constexpr uint8_t kHoursAlarm = 0x05;
constexpr uint8_t kStatusB = 0x0b;

// Status B: the alarm's interrupt, binary rather than BCD values, and the 24-hour clock.
constexpr uint8_t kAlarmInterrupt = 0x20;
constexpr uint8_t kBinary = 0x04;
constexpr uint8_t kTwentyFourHour = 0x02;

// The record's hour, and the minute its kinds count from. A running boot is kind 0.
constexpr uint8_t kRecordHour = 23;
constexpr uint8_t kRecordMinute = 50;
constexpr uint8_t kRunning = 0;
constexpr uint8_t kLastKind = static_cast<uint8_t>(PanicKind::kMachineCheck);

// Added to the kind of a panic that a processor did not stop for.
constexpr uint8_t kUnstopped = kLastKind + 1;
static_assert(kRecordMinute + kUnstopped + kLastKind < 60);

uint8_t read(uint8_t reg) {
  writePort8(kIndex, reg);
  return readPort8(kData);
}

void write(uint8_t reg, uint8_t value) {
  writePort8(kIndex, reg);
  writePort8(kData, value);
}

// Whether the alarm can hold the record: not in use, and with a 24-hour clock, whose hour 23 is
// valid. `binary` says how its values are kept.
bool usable(bool &binary) {
  auto status = read(kStatusB);
  binary = (status & kBinary) != 0;
  return !(status & kAlarmInterrupt) && (status & kTwentyFourHour);
}

uint8_t encode(uint8_t value, bool binary) {
  return binary ? value : static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

// The value, or 0xff for a BCD byte with a digit out of range.
uint8_t decode(uint8_t value, bool binary) {
  if (binary) {
    return value;
  }
  if (((value >> 4) > 9) || ((value & 0xf) > 9)) {
    return 0xff;
  }
  return static_cast<uint8_t>((value >> 4) * 10 + (value & 0xf));
}

// The processor first and the kind last, so a record cut short still names a kind it was given.
void record(uint8_t kind, unsigned processor, bool binary) {
  write(kSecondsAlarm, encode(static_cast<uint8_t>(processor % 60), binary));
  write(kHoursAlarm, encode(kRecordHour, binary));
  write(kMinutesAlarm, encode(static_cast<uint8_t>(kRecordMinute + kind), binary));
}

const char *nameOf(uint8_t kind) {
  switch (static_cast<PanicKind>(kind)) {
  case PanicKind::kOther:
    return "a panic";
  case PanicKind::kSoftLockup:
    return "a soft lockup";
  case PanicKind::kHardLockup:
    return "a hard lockup";
  case PanicKind::kMachineCheck:
    return "a machine check";
  }
  return "a panic";
}
} // namespace

void machineRecordPanic(PanicKind kind, unsigned processor, bool stopped) {
  bool binary = false;
  if (usable(binary)) {
    record(static_cast<uint8_t>(static_cast<uint8_t>(kind) + (stopped ? 0 : kUnstopped)), processor,
           binary);
  }

  // Last, since it calls the firmware, which might not return. Not at all with a processor that did
  // not stop: SetVariable can enter system management mode, whose handler may wait for every
  // processor, and one that takes no NMI takes no SMI either.
  if (stopped) {
    panicvariables::save();
  }
}

namespace panicrecord {
void report() {
  bool binary = false;
  if (!usable(binary)) {
    printf("Panic record: none, since the clock's alarm is in use or keeps a 12-hour clock.\n");
    return;
  }

  auto hour = decode(read(kHoursAlarm), binary);
  auto minute = decode(read(kMinutesAlarm), binary);
  auto processor = decode(read(kSecondsAlarm), binary);
  auto kind = static_cast<uint8_t>(minute - kRecordMinute);
  if ((hour != kRecordHour) || (minute < kRecordMinute) || (kind > kUnstopped + kLastKind) ||
      (kind == kUnstopped) || (processor >= 60)) {
    printf("Panic record: none kept, so whether the last boot panicked is not known.\n");
  } else if (kind == kRunning) {
    printf("Panic record: the last boot ended without a panic.\n");
  } else {
    printf("Panic record: the last boot panicked, %s of processor %u.\n",
           nameOf((kind > kUnstopped) ? static_cast<uint8_t>(kind - kUnstopped) : kind), processor);
    if (kind > kUnstopped) {
      printf("Panic record: a processor took no NMI, so the panic wrote no firmware variables.\n");
    }
  }

  record(kRunning, 0, binary);
}
} // namespace panicrecord
} // namespace desktop::kernel
