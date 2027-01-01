/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the displays
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The coprocessors that run the built-in display and the HDMI port's, and the two IOMMUs in front
// of each, which translate as the kernel starts. The built-in display's are locked, with the boot
// loader's picture on the screen.
namespace desktop::macmodel {
// `screen` is the boot loader's picture, with room after it for the tables the IOMMUs start with.
// Something is in the HDMI port if `plugged`.
void initializeDisplay(uint64_t screen, bool plugged);

// Whether an address is a coprocessor's mailbox's or an IOMMU's. A mailbox's message is 64 bits,
// and every other register 32.
bool isDisplay(uint64_t address);
uint64_t readDisplay(uint64_t address, bool wide);
void writeDisplay(uint64_t address, uint64_t value, bool wide);

// Draws what is on the built-in screen where the boot loader's picture was, in the same format,
// unless that is what is on it, and counts that it has.
void drawDisplay();

// A monitor put into the HDMI port or taken out.
void changeMonitor(bool in);

// For the port's services, with the lock held: copies to or from memory its coprocessor reaches,
// sends a message from one of its endpoints, and tells the driver that it found a display or that
// one is gone.
void reachFromPort(uint64_t address, void *own, uint64_t size, bool write);
void sayFromPort(uint32_t endpoint, uint64_t message);
void tellOfDisplay(bool there);
} // namespace desktop::macmodel
