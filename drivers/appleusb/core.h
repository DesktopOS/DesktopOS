/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The USB controller behind a Mac's USB-C port
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../applephy/phy.h"

#include <cstdint>

// A DesignWare USB 3 controller, as Apple wired it. It can be a device or a host, and as a host it
// is an xHCI controller, whose registers are the first 32 KB of the same window and are Xhci's.
// This is the rest of it: what makes it a host.
namespace desktop::apple_usb {
using apple_phy::Registers;
using apple_phy::Window;

class Core {
public:
  explicit Core(Registers &registers) : registers_(registers) {}

  // Sets up the controller once its PHY is on and it is out of reset. False if it is not one this
  // knows, or did not finish its own reset.
  bool start();

  // Makes it a host.
  void host();

  // Lets go of the PHY, for it to be turned off.
  void stop();

  // What the controller says it is: the kind, and then the version.
  uint32_t identity() const { return identity_; }

private:
  void restPhys(bool rest);

  Registers &registers_;
  uint32_t identity_ = 0;
};
} // namespace desktop::apple_usb
