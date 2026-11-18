/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU video BIOS
 *   Desktop Drivers
 **********************************************************/
#include "vbios.h"

#include "dcn.h"

#include <algorithm>
#include <base/log.h>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// UEFI_ACPI_VFCT and VFCT_IMAGE_HEADER (amdgpu_bios.c): the ACPI header, a UUID, then the offset of
// the first image, each image a header naming the function it is for and its length.
constexpr size_t kVfctImageOffsetAt = 52;
constexpr size_t kVfctHeaderSize = 76;
constexpr size_t kImageHeaderSize = 28;
constexpr size_t kImageVendorAt = 12;
constexpr size_t kImageDeviceAt = 14;
constexpr size_t kImageLengthAt = 24;

// atom_master_list_of_data_tables_v2_1's indexes.
constexpr unsigned kFirmwareInfo = 4;
constexpr unsigned kGpioPinTable = 12;
constexpr unsigned kDisplayObjectInfo = 22;
constexpr unsigned kIntegratedSystemInfo = 30;
// atom_integrated_system_info_v1_11's umachannelnumber, which v1.12 keeps.
constexpr size_t kUmaChannelNumberAt = 43;

// display_object_info_table_v1_4 and _v1_5: the header, the supported devices and the number of
// paths, then each path in 16 bytes, whose first three words are the connector, its record list's
// offset from the table's start, and the encoder. Version 1.4's fifth word is the offset of the
// encoder's record list, which 1.5 does not have.
constexpr size_t kPathCountAt = 6;
constexpr size_t kFirstPathAt = 8;
constexpr size_t kPathSize = 16;
constexpr size_t kEncoderRecordsAt = 8;

// ObjectID.h.
constexpr uint16_t kObjectIdMask = 0x00ff;
constexpr unsigned kEnumIdShift = 8;
constexpr uint16_t kEnumIdMask = 0x0700;
constexpr uint8_t kEncoderUniphy = 0x1e;
constexpr uint8_t kEncoderUniphy1 = 0x20;
constexpr uint8_t kEncoderUniphy2 = 0x21;
constexpr uint8_t kEncoderUniphy3 = 0x25;

// atom_common_record_header's types, and the end of a record list.
constexpr uint8_t kI2cRecord = 1;
constexpr uint8_t kHpdRecord = 2;
constexpr uint8_t kEncoderCapRecord = 20;
constexpr uint8_t kLastRecord = 0xff;

// atom_gpio_pin_assignment: the pin's data register as a dword index, its bit, and its ID.
constexpr size_t kPinSize = 8;
constexpr size_t kPinBitAt = 4;
constexpr size_t kPinIdAt = 6;

// How long a table may wait on the hardware, such as for a PHY's PLL to lock, which takes well
// under a millisecond when it works.
constexpr auto kTableStuckLimit = std::chrono::milliseconds(2000);

// DC_GPIO_HPD_A's bit for each hot plug detect pin (dcn10's hw_translate).
constexpr unsigned kHpdBits[] = {0, 8, 16, 24, 26, 28};

uint16_t le16(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

uint32_t le32(std::span<const uint8_t> bytes, size_t at) {
  return le16(bytes, at) | (uint32_t{le16(bytes, at + 2)} << 16);
}

// translate_encoder_to_transmitter.
std::optional<unsigned> transmitterOf(uint16_t encoder) {
  auto id = encoder & kObjectIdMask;
  auto instance = (encoder & kEnumIdMask) >> kEnumIdShift;
  if ((instance < 1) || (instance > 2)) {
    return std::nullopt;
  }
  switch (id) {
  case kEncoderUniphy:
    return instance - 1;
  case kEncoderUniphy1:
    return 2 + instance - 1;
  case kEncoderUniphy2:
    return 4 + instance - 1;
  case kEncoderUniphy3:
    return (instance == 1) ? std::optional<unsigned>(6) : std::nullopt;
  default:
    return std::nullopt;
  }
}
} // namespace

std::optional<VideoBios> VideoBios::fromVfct(std::span<const uint8_t> vfct, uint16_t vendor,
                                             uint16_t device, std::string &error) {
  if (vfct.size() < kVfctHeaderSize) {
    error = "the VFCT table is too short";
    return std::nullopt;
  }

  // amdgpu_acpi_vfct_bios also matches the function's bus address, which a driver here is not
  // told; an APU's VFCT carries one image.
  for (size_t offset = le32(vfct, kVfctImageOffsetAt); offset + kImageHeaderSize <= vfct.size();) {
    auto length = le32(vfct, offset + kImageLengthAt);
    auto image = offset + kImageHeaderSize;
    if (length > vfct.size() - image) {
      break;
    }
    if ((le16(vfct, offset + kImageVendorAt) == vendor) &&
        (le16(vfct, offset + kImageDeviceAt) == device)) {
      auto atom = AtomBios::parse(
          std::vector<uint8_t>(vfct.begin() + static_cast<ptrdiff_t>(image),
                               vfct.begin() + static_cast<ptrdiff_t>(image + length)),
          error);
      if (!atom) {
        return std::nullopt;
      }
      VideoBios bios(std::move(*atom));
      bios.atom_.setStuckLimit(kTableStuckLimit);
      // atom_firmware_info_v3_1's boot-up clocks, which amdgpu_atom_asic_init passes.
      if (auto info = bios.atom_.dataTable(kFirmwareInfo); info && (info->size >= 16)) {
        auto bytes = bios.atom_.bytes(info->offset, info->size);
        bios.bootupEngineClock_ = le32(bytes, 8);
        bios.bootupMemoryClock_ = le32(bytes, 12);
      }
      // The APU's memory channels, as amdgpu_atomfirmware_get_vram_info counts them, one where
      // the table says none.
      if (auto info = bios.atom_.dataTable(kIntegratedSystemInfo);
          info && (info->format == 1) && ((info->content == 11) || (info->content == 12))) {
        if (auto bytes = bios.atom_.bytes(info->offset, info->size);
            bytes.size() > kUmaChannelNumberAt) {
          bios.memoryChannels_ = std::max<uint32_t>(bytes[kUmaChannelNumberAt], 1);
        }
      }
      return bios;
    }
    offset = image + length;
  }

  char text[96];
  snprintf(text, sizeof(text), "the VFCT table has no image for %04x:%04x", vendor, device);
  error = text;
  return std::nullopt;
}

bool VideoBios::run(const Mmio &mmio, unsigned table, std::span<uint32_t> parameters,
                    const char *what) {
  struct Bus final : AtomBus {
    const Mmio &mmio;
    explicit Bus(const Mmio &mmio) : mmio(mmio) {}
    uint32_t read(uint32_t index) override { return mmio.readIndex(index); }
    void write(uint32_t index, uint32_t value) override { mmio.writeIndex(index, value); }
    void delay(uint32_t microseconds) override { usleep(microseconds); }
  } bus(mmio);

  base::logSync();
  std::string error;
  if (!atom_.execute(bus, table, parameters, error)) {
    base::logError("The video BIOS's table for %s failed: %s.", what, error.c_str());
    return false;
  }
  if (!atom_.anomaly().empty()) {
    base::logWarning("The video BIOS's table for %s: %s.", what, atom_.anomaly().c_str());
  }
  return true;
}

std::vector<DisplayPath> VideoBios::displayPaths(const Mmio &mmio, std::string &why) const {
  std::vector<DisplayPath> found;
  auto objects = atom_.dataTable(kDisplayObjectInfo);
  if (!objects || (objects->format != 1) || ((objects->content != 4) && (objects->content != 5))) {
    why = "the display object table is missing or of an unknown version";
    return found;
  }
  auto table = atom_.bytes(objects->offset, objects->size);
  auto pinTable = atom_.dataTable(kGpioPinTable);
  auto pins = pinTable ? atom_.bytes(pinTable->offset, pinTable->size) : std::span<const uint8_t>();

  // The data register and bit of the pin with `id`, from the GPIO pin table.
  auto pin = [&](uint8_t id) -> std::optional<std::pair<uint32_t, unsigned>> {
    for (size_t at = 4; at + kPinSize <= pins.size(); at += kPinSize) {
      if (pins[at + kPinIdAt] == id) {
        return std::pair{le32(pins, at), unsigned{pins[at + kPinBitAt]}};
      }
    }
    return std::nullopt;
  };

  auto hpdRegister = mmio.index(kDcGpioHpdA);
  auto ddcRegister = mmio.index(kDcGpioDdc1A);
  for (size_t index = 0; index < table[kPathCountAt]; ++index) {
    auto at = kFirstPathAt + index * kPathSize;
    if (at + kPathSize > table.size()) {
      break;
    }
    DisplayPath path;
    path.connector = le16(table, at);
    path.encoder = le16(table, at + 4);
    auto transmitter = transmitterOf(path.encoder);
    if (!transmitter) {
      continue;
    }
    path.transmitter = *transmitter;

    std::optional<unsigned> hpd;
    std::optional<unsigned> aux;
    for (size_t record = le16(table, at + 2);
         (record + 2 <= table.size()) && (table[record] != kLastRecord) && table[record + 1];
         record += table[record + 1]) {
      auto type = table[record];
      if ((record + 4 > table.size()) || ((type != kI2cRecord) && (type != kHpdRecord))) {
        continue;
      }
      auto resolved = pin(table[record + 2]);
      if (!resolved) {
        continue;
      }
      auto [reg, bit] = *resolved;
      if (type == kHpdRecord) {
        for (unsigned line = 0; line < std::size(kHpdBits); ++line) {
          if ((reg == hpdRegister) && (bit == kHpdBits[line])) {
            hpd = line;
          }
        }
      } else if ((reg >= ddcRegister) && ((reg - ddcRegister) % kDdcStride == 0)) {
        aux = (reg - ddcRegister) / kDdcStride;
      }
    }
    if (!hpd || !aux) {
      continue;
    }
    path.hpd = *hpd;
    path.aux = *aux;

    // atom_encoder_caps_record, as get_encoder_cap_record finds it.
    if (objects->content == 4) {
      for (size_t record = le16(table, at + kEncoderRecordsAt);
           record && (record + 2 <= table.size()) && (table[record] != kLastRecord) &&
           table[record + 1];
           record += table[record + 1]) {
        if ((table[record] == kEncoderCapRecord) && (record + 6 <= table.size())) {
          path.encoderCaps = le32(table, record + 2);
          break;
        }
      }
    }
    found.push_back(path);
  }
  return found;
}

std::optional<DisplayPath> VideoBios::embeddedPanel(const Mmio &mmio, std::string &why) const {
  auto paths = displayPaths(mmio, why);
  for (const auto &path : paths) {
    if (path.type() == DisplayPath::kEdp) {
      return path;
    }
  }
  if (why.empty()) {
    why = "no display path is an eDP connector with a UNIPHY, a hot plug pin and an AUX line";
  }
  return std::nullopt;
}
} // namespace desktop::amdgpu
