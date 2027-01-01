/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: a USB-C port
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The first of the laptop's USB-C ports: the chip that runs it, on an I2C controller, and the PHY
// and USB controller behind it. As a host that controller is the board's own, which the kernel does
// not see on the board's PCIe host.
namespace desktop::macmodel {
// Finds the board's controller and gives it an address.
void initializeUsb();

// Whether a register is one of these devices', and which sizes the USB controller's may be read and
// written in besides 32 bits.
bool isUsb(uint64_t address);
bool isUsbHost(uint64_t address);
uint32_t readUsb(uint64_t address, uint32_t size);
void writeUsb(uint64_t address, uint32_t value);

// Whether an address is the board's controller's in the configuration space of the board's PCIe
// host, where there is nothing.
bool isHiddenFunction(uint64_t address);

// Whether the port's chip holds the pin it interrupts with, which is pin kPortPin of the larger pin
// controller's.
constexpr uint32_t kPortPin = 174;
bool portInterrupts();

// A plug put into the port or taken out: what the chip then says of it.
void changePlug(uint32_t status, uint32_t data);
} // namespace desktop::macmodel
