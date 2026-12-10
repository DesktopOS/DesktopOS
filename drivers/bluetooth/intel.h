/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Bluetooth firmware loader
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <base/async.h>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// What the loader needs of the transport an Intel controller is reached through, before Sapphire
// has it: the USB transport's and the PCIe transport's. Events arriving meanwhile are kept for it.
class IntelLink {
public:
  virtual ~IntelLink() = default;

  virtual const std::string &name() const = 0;

  // Sends a command: its opcode, length and parameters. `secure` marks a Secure Send, which a USB
  // bootloader takes on its bulk endpoint. False if the controller did not take it.
  virtual base::Async<bool> send(std::vector<uint8_t> packet, bool secure) = 0;

  // The next event, or nothing once `limit` passes or the controller is gone.
  virtual base::Async<std::optional<std::vector<uint8_t>>>
  event(std::chrono::milliseconds limit) = 0;

  // A download starts or ends: a USB bootloader answers Secure Send on its bulk endpoint.
  virtual void downloading(bool) {}

  // Sends Intel Reset, which boots the firmware just loaded, and returns once the controller is
  // ready to say it booted. It answers the command with nothing, and may reset before taking it.
  virtual base::Async<bool> boot(std::vector<uint8_t> packet) = 0;

  // The firmware said it booted: `operational` for the operational firmware, false for the
  // intermediate loader. A PCIe controller's operational firmware is then moved to D0.
  virtual base::Async<bool> booted(bool operational) = 0;
};

// How the controller is asked. A USB controller (the Wireless-AC 9260's) answers Read Version in
// its older form, which says the hardware variant and whether its bootloader runs, and loads one
// RSA-signed file. A PCIe one (from BlazarI on) is asked in the TLV form, and its bootloader takes
// the intermediate loader and then the operational firmware, each with the header its secure boot
// engine checks; `dsbr` is the platform's UefiCnvCommonDSBR value, which sets the drive strength
// of the controller's link to the radio, or zero where the machine has none.
struct IntelSetup {
  bool tlv = false;
  uint32_t dsbr = 0;
};

// Loads Intel's signed firmware from /Desktop/Firmware/intel-bluetooth into a controller whose
// bootloader runs, and boots it, then sends the firmware its device configuration (DDC) and the
// event mask Linux sets. See drivers/bluetooth.md#intel-firmware.
//
// True once operational firmware runs, whether loaded now or found running, as a USB controller's
// is after a reload of the driver. False if it could not be loaded, when the controller is left as
// it was.
base::Async<bool> loadIntelFirmware(IntelLink &link, const IntelSetup &setup);
} // namespace desktop::bluetooth
