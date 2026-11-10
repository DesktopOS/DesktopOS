/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Interrupt system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stdint.h>

namespace desktop::base {

// Claims an exclusive wired interrupt by normalized device-table number. Flags specify
// kInterruptLevel and kInterruptActiveLow. Requires kCreateInterrupt on system.
// Returns kExists for a claimed line and kInvalid for an unsupported number.
// Arrivals are counted and raise kSignalReady; drivers wait through objectWaitAsync and acknowledge
// after service.
SystemCall SystemCallError interruptCreate(SystemHandle system, uint32_t number, uint32_t flags,
                                           InterruptHandle *interrupt);

// What interruptCreateMessage takes for a processor when the driver has no preference: the
// interrupt goes to the processor the call runs on.
inline constexpr uint32_t kAnyProcessor = 0xffffffff;

// Allocates a message interrupt the device signals, delivered to `processor` (the kernel's number,
// as systemProcessorInfo reports it, or kAnyProcessor), and returns the address/data pair to
// program into it. Requires DeviceRights::kInterrupt. The device's requester (see
// DeviceDescription) is the one an interrupt controller that translates by requester expects, so a
// driver can only allocate interrupts for its own device. Where an IOMMU remaps the device's
// interrupts, as AMD-Vi does for a translated device, the pair names an entry in its requester's
// table rather than a processor and vector, and the entry is removed when the interrupt's last
// handle closes. Returns kInvalid for a processor the machine does not have, and kNoCall when the
// machine has no message interrupts or has run out.
SystemCall SystemCallError interruptCreateMessage(DeviceHandle device, uint32_t processor,
                                                  InterruptHandle *interrupt, uint64_t *address,
                                                  uint32_t *data);

// Discards the arrivals counted so far, clearing kSignalReady, and unmasks a wired line. Call
// after clearing the device source and before reading the device's work: an arrival for work
// posted before the call is discarded with the rest. See drivers/README.md. Requires kAck.
// Acknowledging an already unmasked line is harmless.
//
// `arrived`, unless null, receives when the first of the arrivals discarded was taken, in
// microseconds on the monotonic clock, or zero if there were none: when the device asked, which a
// driver stamps on the work it reads, as input drivers do on their events (see
// library/trace.md#input-to-photon).
SystemCall SystemCallError interruptAck(InterruptHandle interrupt, uint64_t *arrived);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/interrupt.calls.h>
