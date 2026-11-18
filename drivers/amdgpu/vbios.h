/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU video BIOS
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "atom.h"
#include "registers.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// atom_master_list_of_command_functions_v2_1's indexes of the command tables this driver runs, and
// the versions of their parameter structures it fills, which amdgpu's display core takes on
// DCN 1.0: asic_init, DIG encoder control 1.5, set pixel clock 1.7, display power gating 2.1 and
// dig1transmittercontrol 1.6.
namespace atom {
inline constexpr unsigned kAsicInit = 0;
inline constexpr unsigned kDigEncoderControl = 4;
inline constexpr unsigned kSetPixelClock = 12;
inline constexpr unsigned kEnableDispPowerGating = 13;
inline constexpr unsigned kTransmitterControl = 76;

// ATOM_TRANSMITTER_ACTION_*.
inline constexpr uint8_t kActionDisable = 0;
inline constexpr uint8_t kActionEnable = 1;
inline constexpr uint8_t kActionBacklightOff = 2;
inline constexpr uint8_t kActionBacklightOn = 3;
inline constexpr uint8_t kActionInit = 7;
inline constexpr uint8_t kActionSetupVoltageSwing = 11;
inline constexpr uint8_t kActionPowerOn = 12;
inline constexpr uint8_t kActionPowerOff = 13;

// atom_encode_mode_def, which the pixel clock, encoder and transmitter tables share, and
// ATOM_TRANSMITTER_DIGMODE_V6_DVI, which amdgpu passes where no signal is named.
inline constexpr uint8_t kModeDp = 0;
inline constexpr uint8_t kModeDvi = 2;
inline constexpr uint8_t kModeHdmi = 3;

// atom_pll_def's: the DP DTO, and the PHY PLL of each UNIPHY from A.
inline constexpr uint8_t kPllDpDto = 11;
inline constexpr uint8_t kPllComboPhy0 = 20;

// ATOM_ENCODER_CMD_STREAM_SETUP, and set_pixel_clock_parameter_v1_7's flag that makes a clock of
// zero power the PLL down.
inline constexpr uint8_t kEncoderStreamSetup = 0x0f;
inline constexpr uint8_t kPixelClockForcePll = 0x01;
// ATOM_CRTC_INVALID, the timing generator a PLL powered down is for.
inline constexpr uint8_t kNoTimingGenerator = 0xff;
} // namespace atom

// Where the board wired one of its display connectors, from the video BIOS's display object table,
// as amdgpu's display core resolves it: the connector, the encoder whose transmitter drives it, and
// the pins behind its hot plug detect and DDC records, through the GPIO pin table.
struct DisplayPath {
  // The connector's and encoder's object IDs (ObjectID.h), whole.
  uint16_t connector = 0;
  uint16_t encoder = 0;
  // The transmitter, 0 for UNIPHY A, which is also the DIG and DP encoder instance driving it.
  unsigned transmitter = 0;
  // The hot plug detect block from 0; AtomBIOS numbers them from 1.
  unsigned hpd = 0;
  // The AUX channel from 0, which is the DDC line from 1 less one, and the I2C engine's line.
  unsigned aux = 0;

  // ObjectID.h's connector types this driver tells apart.
  static constexpr uint8_t kHdmi = 0x0c;
  static constexpr uint8_t kDisplayPort = 0x13;
  static constexpr uint8_t kEdp = 0x14;
  uint8_t type() const { return static_cast<uint8_t>(connector & 0xff); }

  // The encoder's capability record (atom_encoder_caps_record), where the table has one: whether
  // the board qualified DisplayPort's HBR2 and HBR3 on this path, and whether its connector is
  // USB-C.
  std::optional<uint32_t> encoderCaps;
  static constexpr uint32_t kHbr2Enabled = 0x02;
  static constexpr uint32_t kHbr3Enabled = 0x08;
  static constexpr uint32_t kUsbC = 0x100;
  bool usbC() const { return encoderCaps && (*encoderCaps & kUsbC); }

  // The fastest DisplayPort link rate the path takes (LINK_BW_SET), as dcn10_link_encoder_construct
  // and dcn10_link_encoder_get_max_link_cap work it out: HBR3 where the record does not say
  // otherwise, since DCN 1.0's encoders take it, and otherwise HBR3 or HBR2 where the record
  // enables it, and HBR.
  uint8_t maxLinkRate() const {
    if (!encoderCaps) {
      return 0x1e;
    }
    return (*encoderCaps & kHbr3Enabled) ? 0x1e : (*encoderCaps & kHbr2Enabled) ? 0x14 : 0x0a;
  }
};

// The video BIOS of an APU, which the system firmware hands to the operating system in ACPI's VFCT
// table (UEFI_ACPI_VFCT in amdgpu_bios.c), since an APU has no option ROM of its own.
class VideoBios {
public:
  // The image in `vfct`, the whole VFCT table, for the function with this vendor and device ID.
  // Empty, with `error` set, if none is there or it is not an AtomBIOS image.
  static std::optional<VideoBios> fromVfct(std::span<const uint8_t> vfct, uint16_t vendor,
                                           uint16_t device, std::string &error);

  AtomBios &atom() { return atom_; }
  const AtomBios &atom() const { return atom_; }

  // Runs command table `table` against the registers `mmio` reaches, with `parameters` read and
  // written in place. The log is flushed first, since a table can hang the display, and a failure
  // or anything amdgpu would log and carry on from is logged, naming `what` it was for. A table
  // may wait on the hardware for 2 s, far less than amdgpu's 20 s, since the driver does nothing
  // else meanwhile and link training calls the PHY's tables up to four times over. False if the
  // table failed.
  bool run(const Mmio &mmio, unsigned table, std::span<uint32_t> parameters, const char *what);

  // Every display path whose encoder is a UNIPHY and whose records name a hot plug pin and a DDC
  // line this driver knows, in the table's order. Empty, with `why` set, if the table is missing or
  // of a version this driver does not read.
  std::vector<DisplayPath> displayPaths(const Mmio &mmio, std::string &why) const;

  // The first display path whose connector is eDP. Empty, with `why` set, if there is none.
  std::optional<DisplayPath> embeddedPanel(const Mmio &mmio, std::string &why) const;

  // The clocks firmware_info gives for asic_init, in units of 10 kHz.
  uint32_t bootupEngineClock() const { return bootupEngineClock_; }
  uint32_t bootupMemoryClock() const { return bootupMemoryClock_; }

  // How many channels the APU's memory has, from the integrated system information table, which
  // amdgpu's display core sizes the memory's bandwidth by; zero if the table is missing or of a
  // version this driver does not read.
  uint32_t memoryChannels() const { return memoryChannels_; }

private:
  explicit VideoBios(AtomBios atom) : atom_(std::move(atom)) {}

  AtomBios atom_;
  uint32_t bootupEngineClock_ = 0;
  uint32_t bootupMemoryClock_ = 0;
  uint32_t memoryChannels_ = 0;
};
} // namespace desktop::amdgpu
