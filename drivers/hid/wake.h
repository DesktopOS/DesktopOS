/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Which HID functions wake the machine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <hid.capnp.h>

// The rule the HID class drivers share for answering DeviceProvider.suspend: whether a function's
// device should wake the machine. See drivers/README.md#waking-the-machine.
namespace desktop::hid {
// Whether a mouse or pointer collection on an interface declaring `boot` is moved by its device's
// keys, so that a keyboard reporting it may still wake the machine. A keyboard's firmware puts the
// pointer its keys move on an interface that declares no boot protocol, as QMK's mouse keys are. A
// mouse declares itself a boot mouse so that firmware can use it, and so does a wireless
// receiver's. Only USB says, so a pointer on another bus counts as a mouse.
inline bool keysMovePointer(::HidBoot boot) { return boot == ::HidBoot::NONE; }
} // namespace desktop::hid
