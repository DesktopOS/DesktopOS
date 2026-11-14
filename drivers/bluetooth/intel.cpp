/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Bluetooth firmware loader
 *   Desktop Drivers
 **********************************************************/
#include "intel.h"

#include "intel_firmware.h"

#include <base/log.h>
#include <base/system/time.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace desktop::bluetooth {
namespace {
using namespace std::chrono_literals;

constexpr const char *kFirmwareDirectory = "/Desktop/Firmware/intel-bluetooth";

// Intel's vendor commands.
constexpr uint16_t kReset = 0xfc01;
constexpr uint16_t kReadVersion = 0xfc05;
constexpr uint16_t kSecureSend = 0xfc09;
constexpr uint16_t kReadBootParams = 0xfc0d;
constexpr uint16_t kSetEventMask = 0xfc52;
constexpr uint16_t kWriteDdc = 0xfc8b;

constexpr uint8_t kEventCommandComplete = 0x0e;
constexpr uint8_t kEventCommandStatus = 0x0f;
constexpr uint8_t kEventVendor = 0xff;

// The vendor events the bootloader sends: the download checked, and the firmware booted.
constexpr uint8_t kVendorDownloaded = 0x06;
constexpr uint8_t kVendorBooted = 0x02;

constexpr uint8_t kPlatform = 0x37;
constexpr uint8_t kVariantBootloader = 0x06;
constexpr uint8_t kVariantOperational = 0x23;

// How long each step may take, as Linux allows: a command, the bootloader's check of the whole
// download, and the boot.
constexpr auto kCommandWait = 2000ms;
constexpr auto kDownloadWait = 5000ms;
constexpr auto kBootWait = 1000ms;

// The events Linux has the firmware report (btintel): its boot, SCO rejections, the PTT switch,
// scan status, and its fatal and system exceptions.
constexpr uint8_t kEventMask[8] = {0x87, 0x0c, 0, 0, 0, 0, 0, 0};

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

std::vector<uint8_t> packet(uint16_t opcode, const uint8_t *parameters, size_t length) {
  std::vector<uint8_t> bytes{static_cast<uint8_t>(opcode), static_cast<uint8_t>(opcode >> 8),
                             static_cast<uint8_t>(length)};
  bytes.insert(bytes.end(), parameters, parameters + length);
  return bytes;
}

// Waits for a vendor event with `code`, skipping others, for at most `limit`.
base::Async<bool> vendorEvent(UsbController &usb, uint8_t code, std::chrono::milliseconds limit) {
  auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    auto event = co_await usb.event(std::max(left, 1ms));
    if (!event) {
      co_return false;
    }
    if ((event->size() >= 3) && ((*event)[0] == kEventVendor) && ((*event)[2] == code)) {
      co_return true;
    }
    base::logDebug("%s: event %02x while waiting for vendor event %02x.", usb.name().c_str(),
                   (*event)[0], code);
  }
  co_return false;
}

// Sends a command, on the control endpoint or as Secure Send goes to a bootloader on the bulk
// endpoint, and waits for its Command Complete: its return parameters, from its status on, or
// nothing if it failed or none came.
base::Async<std::optional<std::vector<uint8_t>>> ask(UsbController &usb, uint16_t opcode,
                                                     const uint8_t *parameters, size_t length,
                                                     bool bulk = false) {
  auto bytes = packet(opcode, parameters, length);
  auto sent =
      bulk ? co_await usb.bulkCommand(std::move(bytes)) : co_await usb.command(std::move(bytes));
  if (!sent) {
    base::logError("%s did not take command %04x.", usb.name().c_str(), opcode);
    co_return std::nullopt;
  }
  auto deadline = std::chrono::steady_clock::now() + kCommandWait;
  while (std::chrono::steady_clock::now() < deadline) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    auto event = co_await usb.event(std::max(left, 1ms));
    if (!event) {
      break;
    }
    const auto &got = *event;
    if ((got[0] == kEventCommandComplete) && (got.size() >= 6) &&
        ((got[3] | (got[4] << 8)) == opcode)) {
      if (got[5] != 0) {
        base::logError("%s: command %04x failed with status %02x.", usb.name().c_str(), opcode,
                       got[5]);
        co_return std::nullopt;
      }
      co_return std::vector<uint8_t>(got.begin() + 5, got.end());
    }
    if ((got[0] == kEventCommandStatus) && (got.size() >= 6) &&
        ((got[4] | (got[5] << 8)) == opcode) && got[2]) {
      base::logError("%s: command %04x failed with status %02x.", usb.name().c_str(), opcode,
                     got[2]);
      co_return std::nullopt;
    }
    base::logDebug("%s: event %02x while waiting for command %04x.", usb.name().c_str(), got[0],
                   opcode);
  }
  base::logError("%s did not answer command %04x.", usb.name().c_str(), opcode);
  co_return std::nullopt;
}

std::optional<std::vector<uint8_t>> readFile(const std::string &path) {
  auto *file = std::fopen(path.c_str(), "rb");
  if (!file) {
    base::logError("Could not open %s: %s.", path.c_str(), std::strerror(errno));
    return std::nullopt;
  }
  std::vector<uint8_t> bytes;
  uint8_t chunk[4096];
  size_t got = 0;
  while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
    bytes.insert(bytes.end(), chunk, chunk + got);
  }
  auto failed = std::ferror(file);
  std::fclose(file);
  if (failed) {
    base::logError("Could not read %s.", path.c_str());
    return std::nullopt;
  }
  return bytes;
}

// Read Version in its older form: the hardware and the firmware running.
struct Version {
  uint8_t platform = 0;
  uint8_t variant = 0;
  uint8_t revision = 0;
  uint8_t firmwareVariant = 0;
  uint8_t firmwareRevision = 0;
  uint8_t build = 0;
  uint8_t week = 0;
  uint8_t year = 0;
  uint8_t patch = 0;
};

base::Async<std::optional<Version>> readVersion(UsbController &usb) {
  auto answered = co_await ask(usb, kReadVersion, nullptr, 0);
  if (!answered || (answered->size() < 10)) {
    co_return std::nullopt;
  }
  const auto &bytes = *answered;
  Version version{bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
                  bytes[6], bytes[7], bytes[8], bytes[9]};
  base::logInfo("%s: Intel hardware platform %02x variant %02x revision %02x; firmware variant "
                "%02x revision %02x, build %u week %u 20%02u, patch %u.",
                usb.name().c_str(), version.platform, version.variant, version.revision,
                version.firmwareVariant, version.firmwareRevision, version.build, version.week,
                version.year, version.patch);
  co_return version;
}

// Sends the file to the bootloader, a Secure Send command a fragment (intel_firmware.h).
base::Async<bool> download(UsbController &usb, const std::vector<uint8_t> &file,
                           const intel::Plan &plan) {
  for (const auto &fragment : plan.fragments) {
    std::vector<uint8_t> parameters{fragment.type};
    parameters.insert(parameters.end(), file.begin() + static_cast<long>(fragment.offset),
                      file.begin() + static_cast<long>(fragment.offset + fragment.length));
    if (!(co_await ask(usb, kSecureSend, parameters.data(), parameters.size(), true))) {
      base::logError("%s did not take the firmware at offset %zu.", usb.name().c_str(),
                     fragment.offset);
      co_return false;
    }
  }
  co_return true;
}

// The device configuration: records of a length and that many bytes, each sent with its length.
base::Async<bool> configure(UsbController &usb, const std::vector<uint8_t> &ddc) {
  size_t at = 0;
  unsigned records = 0;
  while (at < ddc.size()) {
    size_t length = ddc[at] + 1;
    if (at + length > ddc.size()) {
      base::logError("The device configuration ends partway through a record.");
      co_return false;
    }
    if (!(co_await ask(usb, kWriteDdc, ddc.data() + at, length))) {
      co_return false;
    }
    at += length;
    ++records;
  }
  base::logInfo("%s: sent %u device configuration record(s).", usb.name().c_str(), records);
  co_return true;
}
} // namespace

base::Async<bool> loadIntelFirmware(UsbController &usb) {
  auto version = co_await readVersion(usb);
  if (!version) {
    base::logError("%s did not say what it runs.", usb.name().c_str());
    co_return false;
  }
  if (version->platform != kPlatform) {
    base::logError("%s is not a hardware platform this loads.", usb.name().c_str());
    co_return false;
  }

  if (version->firmwareVariant == kVariantOperational) {
    // Running since an earlier load, which also sent the device configuration.
    base::logInfo("%s: its firmware is already running.", usb.name().c_str());
  } else if (version->firmwareVariant != kVariantBootloader) {
    base::logError("%s runs firmware variant %02x, which this does not know.", usb.name().c_str(),
                   version->firmwareVariant);
    co_return false;
  } else {
    auto variant = version->variant;
    std::string name;
    char written[64];
    auto params = co_await ask(usb, kReadBootParams, nullptr, 0);
    if (!params || (params->size() < 23)) {
      base::logError("%s did not give its boot parameters.", usb.name().c_str());
      co_return false;
    }
    const auto &boot = *params;
    auto deviceRevision = static_cast<uint16_t>(boot[4] | (boot[5] << 8));
    base::logInfo("%s: bootloader with secure boot %u, OTP lock %u, API lock %u, debug lock %u, "
                  "device revision %04x, minimum firmware build %u week %u 20%02u, limited "
                  "command completes %u.",
                  usb.name().c_str(), boot[6], boot[9], boot[10], boot[11], deviceRevision,
                  boot[18], boot[19], boot[20], boot[21]);
    if (boot[21]) {
      base::logError("%s acknowledges firmware fragments in a way this does not support.",
                     usb.name().c_str());
      co_return false;
    }
    if ((variant == 0x0b) || (variant == 0x0c)) {
      snprintf(written, sizeof(written), "ibt-%u-%u", variant, deviceRevision);
    } else if ((variant >= 0x11) && (variant <= 0x14)) {
      snprintf(written, sizeof(written), "ibt-%u-%u-%u", variant, version->revision,
               version->firmwareRevision);
    } else {
      base::logError("%s is hardware variant %02x, which this does not load.", usb.name().c_str(),
                     variant);
      co_return false;
    }
    name = written;

    auto file = readFile(std::string(kFirmwareDirectory) + "/" + name + ".sfi");
    if (!file) {
      co_return false;
    }
    auto plan = intel::plan(*file);
    if (!plan) {
      base::logError("%s.sfi is not firmware this can send: it needs an RSA header, and commands "
                     "that end where the file does and say where to boot.",
                     name.c_str());
      co_return false;
    }
    base::logInfo("%s: sending %s.sfi, build %u week %u 20%02u, in %zu fragments.",
                  usb.name().c_str(), name.c_str(), plan->build, plan->week, plan->year,
                  plan->fragments.size());
    auto bootAddress = plan->bootAddress;

    // The bootloader answers Secure Send on the bulk endpoint until the firmware boots.
    usb.setBulkEvents(true);
    auto started = now();
    auto downloaded = co_await download(usb, *file, *plan);
    if (downloaded && !(co_await vendorEvent(usb, kVendorDownloaded, kDownloadWait))) {
      base::logError("%s did not finish checking the firmware.", usb.name().c_str());
      downloaded = false;
    }
    if (!downloaded) {
      usb.setBulkEvents(false);
      co_return false;
    }
    auto checked = now();
    base::logInfo("%s: sent %s.sfi, %zu bytes, in %llu ms; boot address %08x.", usb.name().c_str(),
                  name.c_str(), file->size(),
                  static_cast<unsigned long long>((checked - started) / 1000), bootAddress);

    // Intel Reset boots the firmware at the address the download gave. The firmware says it booted
    // with a vendor event, which is what this waits for: Linux waits for a Command Complete first
    // and Bumble for none, and the controller may reset before its control transfer finishes, so
    // a failed send is not taken as a failed boot.
    uint8_t reset[8] = {0x00,
                        0x01,
                        0x00,
                        0x01,
                        static_cast<uint8_t>(bootAddress),
                        static_cast<uint8_t>(bootAddress >> 8),
                        static_cast<uint8_t>(bootAddress >> 16),
                        static_cast<uint8_t>(bootAddress >> 24)};
    if (!(co_await usb.command(packet(kReset, reset, sizeof(reset))))) {
      base::logWarning("%s did not finish taking Intel Reset; waiting for it to boot anyway.",
                       usb.name().c_str());
    }
    auto booted = co_await vendorEvent(usb, kVendorBooted, kBootWait);
    usb.setBulkEvents(false);
    if (!booted) {
      base::logError("%s did not boot its firmware.", usb.name().c_str());
      co_return false;
    }
    base::logInfo("%s: the firmware booted in %llu ms.", usb.name().c_str(),
                  static_cast<unsigned long long>((now() - checked) / 1000));

    version = co_await readVersion(usb);
    if (!version || (version->firmwareVariant != kVariantOperational)) {
      base::logError("%s did not come up running its firmware.", usb.name().c_str());
      co_return false;
    }

    if (auto ddc = readFile(std::string(kFirmwareDirectory) + "/" + name + ".ddc")) {
      if (!(co_await configure(usb, *ddc))) {
        base::logWarning("%s did not take its device configuration.", usb.name().c_str());
      }
    }
  }

  if (!(co_await ask(usb, kSetEventMask, kEventMask, sizeof(kEventMask)))) {
    base::logWarning("%s did not take Intel's event mask; its exceptions will not be reported.",
                     usb.name().c_str());
  }
  co_return true;
}
} // namespace desktop::bluetooth
