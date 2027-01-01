/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the HDMI port
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// What the HDMI port has besides a display's coprocessor, which is in display.cpp: the services the
// coprocessor and its driver use of each other's, the PHY it sends through, the crossbar before
// that, and the pin that says something is plugged in. README.md says how something is.
namespace desktop::macmodel {
// The coprocessor's endpoints for the services, a bit for each from 32 on, and a message to one.
// Called with the display's lock held, as the next two are.
constexpr uint32_t kServiceEndpoints = (1u << 0x00) | (1u << 0x03) | (1u << 0x08) | (1u << 0x0a);
void hearService(uint32_t endpoint, uint64_t message);

// A monitor was plugged in or taken out, or is there as the kernel starts.
void changePort(bool in);

// Stops the run unless the port is ready for a picture.
void needLink();

// Whether a register is the PHY's or the crossbar's. Every one is 32 bits.
bool isPort(uint64_t address);
uint32_t readPortRegister(uint64_t address);
void writePortRegister(uint64_t address, uint32_t value);

// Whether the chip that makes HDMI of the PHY's lanes holds its pin high, which is pin kPlugPin of
// the smaller pin controller's.
constexpr uint32_t kPlugPin = 15;
bool somethingPlugged();
} // namespace desktop::macmodel
