/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Bluetooth firmware loader
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "usb.h"

#include <base/async.h>

namespace desktop::bluetooth {
// Intel's USB Bluetooth controllers start in a bootloader that takes signed firmware, which this
// loads from /Desktop/Firmware/intel-bluetooth and boots, then sends the firmware its device
// configuration (DDC) and the event mask Linux sets. Written from FreeBSD's iwmbtfw
// (BSD-2-Clause), checked against Bumble's Intel driver (Apache-2.0), for the controllers that
// answer Read Version in its older form with hardware variants 0x0b, 0x0c and 0x11 to 0x14, as the
// Wireless-AC 9260's does. See drivers/bluetooth.md#the-hardware.
//
// True once operational firmware runs, whether loaded now or found running, as it is after a
// reload of the driver. False if it could not be loaded, when the controller is left as it was.
base::Async<bool> loadIntelFirmware(UsbController &usb);
} // namespace desktop::bluetooth
