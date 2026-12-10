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

#include <algorithm>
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
constexpr uint16_t kSetDsbr = 0xfc0a;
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

// The hardware variants whose bootloader answers Read Version in its TLV form and loads the
// intermediate loader first, as Linux's btintel_pcie takes them: BlazarI, Scorpius Peak and its
// successors, BlazarIW and Draco.
constexpr uint8_t kVariantBlazarI = 0x1e;
constexpr uint8_t kVariantBlazarIW = 0x22;
constexpr uint8_t kVariantLastTlv = 0x23;

// How long each step may take, as Linux allows: a command, the bootloader's check of the whole
// download, the boot, and a PCIe controller's move to D0 after it.
constexpr auto kCommandWait = 2000ms;
constexpr auto kDownloadWait = 5000ms;
constexpr auto kLegacyBootWait = 1000ms;
constexpr auto kBootWait = 5000ms;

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

// Waits for a vendor event with `code`, skipping others, for at most `limit`: its parameters after
// the code, or nothing.
base::Async<std::optional<std::vector<uint8_t>>> vendorEvent(IntelLink &link, uint8_t code,
                                                             std::chrono::milliseconds limit) {
  auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    auto event = co_await link.event(std::max(left, 1ms));
    if (!event) {
      co_return std::nullopt;
    }
    if ((event->size() >= 3) && ((*event)[0] == kEventVendor) && ((*event)[2] == code)) {
      co_return std::vector<uint8_t>(event->begin() + 3, event->end());
    }
    base::logDebug("%s: event %02x while waiting for vendor event %02x.", link.name().c_str(),
                   (*event)[0], code);
  }
  co_return std::nullopt;
}

// Sends a command and waits for its Command Complete: its return parameters, from its status on,
// or nothing if it failed or none came. `secure` as for IntelLink::send.
base::Async<std::optional<std::vector<uint8_t>>> ask(IntelLink &link, uint16_t opcode,
                                                     const uint8_t *parameters, size_t length,
                                                     bool secure = false) {
  if (!(co_await link.send(packet(opcode, parameters, length), secure))) {
    base::logError("%s did not take command %04x.", link.name().c_str(), opcode);
    co_return std::nullopt;
  }
  auto deadline = std::chrono::steady_clock::now() + kCommandWait;
  while (std::chrono::steady_clock::now() < deadline) {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    auto event = co_await link.event(std::max(left, 1ms));
    if (!event) {
      break;
    }
    const auto &got = *event;
    if ((got[0] == kEventCommandComplete) && (got.size() >= 6) &&
        ((got[3] | (got[4] << 8)) == opcode)) {
      if (got[5] != 0) {
        base::logError("%s: command %04x failed with status %02x.", link.name().c_str(), opcode,
                       got[5]);
        co_return std::nullopt;
      }
      co_return std::vector<uint8_t>(got.begin() + 5, got.end());
    }
    if ((got[0] == kEventCommandStatus) && (got.size() >= 6) &&
        ((got[4] | (got[5] << 8)) == opcode) && got[2]) {
      base::logError("%s: command %04x failed with status %02x.", link.name().c_str(), opcode,
                     got[2]);
      co_return std::nullopt;
    }
    base::logDebug("%s: event %02x while waiting for command %04x.", link.name().c_str(), got[0],
                   opcode);
  }
  base::logError("%s did not answer command %04x.", link.name().c_str(), opcode);
  co_return std::nullopt;
}

std::optional<std::vector<uint8_t>> readFile(const std::string &name) {
  auto path = std::string(kFirmwareDirectory) + "/" + name;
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

// Sends the file to the bootloader, a Secure Send command a fragment (intel_firmware.h).
base::Async<bool> download(IntelLink &link, const std::vector<uint8_t> &file,
                           const intel::Plan &plan) {
  for (const auto &fragment : plan.fragments) {
    std::vector<uint8_t> parameters{fragment.type};
    parameters.insert(parameters.end(), file.begin() + static_cast<long>(fragment.offset),
                      file.begin() + static_cast<long>(fragment.offset + fragment.length));
    if (!(co_await ask(link, kSecureSend, parameters.data(), parameters.size(), true))) {
      base::logError("%s did not take the firmware at offset %zu.", link.name().c_str(),
                     fragment.offset);
      co_return false;
    }
  }
  co_return true;
}

// The device configuration: a command a record (intel_firmware.h).
base::Async<bool> configure(IntelLink &link, const std::vector<uint8_t> &ddc) {
  auto records = intel::records(ddc);
  if (!records) {
    base::logError("The device configuration has a record this cannot send.");
    co_return false;
  }
  for (const auto &record : *records) {
    if (!(co_await ask(link, kWriteDdc, ddc.data() + record.offset, record.length))) {
      co_return false;
    }
  }
  base::logInfo("%s: sent %zu device configuration record(s).", link.name().c_str(),
                records->size());
  co_return true;
}

base::Async<bool> setEventMask(IntelLink &link) {
  if (!(co_await ask(link, kSetEventMask, kEventMask, sizeof(kEventMask)))) {
    base::logWarning("%s did not take Intel's event mask; its exceptions will not be reported.",
                     link.name().c_str());
  }
  co_return true;
}

// Read Version in its older form: the hardware and the firmware running.
struct LegacyVersion {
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

base::Async<std::optional<LegacyVersion>> readLegacyVersion(IntelLink &link) {
  auto answered = co_await ask(link, kReadVersion, nullptr, 0);
  if (!answered || (answered->size() < 10)) {
    co_return std::nullopt;
  }
  const auto &bytes = *answered;
  LegacyVersion version{bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
                        bytes[6], bytes[7], bytes[8], bytes[9]};
  base::logInfo("%s: Intel hardware platform %02x variant %02x revision %02x; firmware variant "
                "%02x revision %02x, build %u week %u 20%02u, patch %u.",
                link.name().c_str(), version.platform, version.variant, version.revision,
                version.firmwareVariant, version.firmwareRevision, version.build, version.week,
                version.year, version.patch);
  co_return version;
}

// The Wireless-AC 9260's sequence, written from FreeBSD's iwmbtfw (BSD-2-Clause) and checked
// against Bumble's Intel driver (Apache-2.0), for the controllers that answer Read Version in its
// older form with hardware variants 0x0b, 0x0c and 0x11 to 0x14.
base::Async<bool> loadLegacy(IntelLink &link) {
  auto version = co_await readLegacyVersion(link);
  if (!version) {
    base::logError("%s did not say what it runs.", link.name().c_str());
    co_return false;
  }
  if (version->platform != kPlatform) {
    base::logError("%s is not a hardware platform this loads.", link.name().c_str());
    co_return false;
  }

  if (version->firmwareVariant == kVariantOperational) {
    // Running since an earlier load, which also sent the device configuration.
    base::logInfo("%s: its firmware is already running.", link.name().c_str());
    co_return co_await setEventMask(link);
  }
  if (version->firmwareVariant != kVariantBootloader) {
    base::logError("%s runs firmware variant %02x, which this does not know.", link.name().c_str(),
                   version->firmwareVariant);
    co_return false;
  }

  auto variant = version->variant;
  auto params = co_await ask(link, kReadBootParams, nullptr, 0);
  if (!params || (params->size() < 23)) {
    base::logError("%s did not give its boot parameters.", link.name().c_str());
    co_return false;
  }
  const auto &boot = *params;
  auto deviceRevision = static_cast<uint16_t>(boot[4] | (boot[5] << 8));
  base::logInfo("%s: bootloader with secure boot %u, OTP lock %u, API lock %u, debug lock %u, "
                "device revision %04x, minimum firmware build %u week %u 20%02u, limited "
                "command completes %u.",
                link.name().c_str(), boot[6], boot[9], boot[10], boot[11], deviceRevision, boot[18],
                boot[19], boot[20], boot[21]);
  if (boot[21]) {
    base::logError("%s acknowledges firmware fragments in a way this does not support.",
                   link.name().c_str());
    co_return false;
  }
  char written[64];
  if ((variant == 0x0b) || (variant == 0x0c)) {
    snprintf(written, sizeof(written), "ibt-%u-%u", variant, deviceRevision);
  } else if ((variant >= 0x11) && (variant <= 0x14)) {
    snprintf(written, sizeof(written), "ibt-%u-%u-%u", variant, version->revision,
             version->firmwareRevision);
  } else {
    base::logError("%s is hardware variant %02x, which this does not load.", link.name().c_str(),
                   variant);
    co_return false;
  }
  std::string name = written;

  auto file = readFile(name + ".sfi");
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
                link.name().c_str(), name.c_str(), plan->build, plan->week, plan->year,
                plan->fragments.size());
  auto bootAddress = plan->bootAddress;

  link.downloading(true);
  auto started = now();
  auto downloaded = co_await download(link, *file, *plan);
  if (downloaded && !(co_await vendorEvent(link, kVendorDownloaded, kDownloadWait))) {
    base::logError("%s did not finish checking the firmware.", link.name().c_str());
    downloaded = false;
  }
  if (!downloaded) {
    link.downloading(false);
    co_return false;
  }
  auto checked = now();
  base::logInfo("%s: sent %s.sfi, %zu bytes, in %llu ms; boot address %08x.", link.name().c_str(),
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
  if (!(co_await link.boot(packet(kReset, reset, sizeof(reset))))) {
    base::logWarning("%s did not finish taking Intel Reset; waiting for it to boot anyway.",
                     link.name().c_str());
  }
  auto booted = co_await vendorEvent(link, kVendorBooted, kLegacyBootWait);
  link.downloading(false);
  if (!booted) {
    base::logError("%s did not boot its firmware.", link.name().c_str());
    co_return false;
  }
  base::logInfo("%s: the firmware booted in %llu ms.", link.name().c_str(),
                static_cast<unsigned long long>((now() - checked) / 1000));

  version = co_await readLegacyVersion(link);
  if (!version || (version->firmwareVariant != kVariantOperational)) {
    base::logError("%s did not come up running its firmware.", link.name().c_str());
    co_return false;
  }

  if (auto ddc = readFile(name + ".ddc")) {
    if (!(co_await configure(link, *ddc))) {
      base::logWarning("%s did not take its device configuration.", link.name().c_str());
    }
  }
  co_return co_await setEventMask(link);
}

// Read Version in its TLV form.
base::Async<std::optional<intel::Version>> readVersion(IntelLink &link) {
  const uint8_t all = 0xff;
  auto answered = co_await ask(link, kReadVersion, &all, 1);
  if (!answered) {
    co_return std::nullopt;
  }
  auto version = intel::parseVersion(answered->data() + 1, answered->size() - 1);
  if (!version) {
    base::logError("%s gave a version this cannot read.", link.name().c_str());
    co_return std::nullopt;
  }
  const char *image = version->imageType == intel::kImageBootloader     ? "bootloader"
                      : version->imageType == intel::kImageIntermediate ? "intermediate loader"
                      : version->imageType == intel::kImageOperational  ? "operational firmware"
                                                                        : "unknown image";
  base::logInfo("%s: Intel CNVi %08x, CNVr %08x, hardware variant %02x; %s %02x, build %u of "
                "week %u 20%02u, type %u; secure boot %u (engine %u), OTP lock %u, API lock %u, "
                "debug lock %u, minimum firmware build %u week %u 20%02u.",
                link.name().c_str(), version->cnviTop, version->cnvrTop, version->variant(), image,
                version->imageType, version->buildNumber, version->timestamp & 0xff,
                version->timestamp >> 8, version->buildType, version->secureBoot, version->sbeType,
                version->otpLock, version->apiLock, version->debugLock, version->minimumBuild,
                version->minimumWeek, version->minimumYear);
  co_return version;
}

// Sends the file a controller answering `version` loads next and boots it, as Linux's
// btintel_prepare_fw_download_tlv and btintel_boot do: the header its secure boot engine checks,
// the commands, the bootloader's check, Intel Reset at the address the file gives, and the vendor
// event that says the image booted.
base::Async<bool> loadImage(IntelLink &link, const intel::Version &version) {
  auto name = intel::firmwareName(version, "sfi");
  auto file = readFile(name);
  if (!file) {
    co_return false;
  }
  auto signature =
      version.sbeType == 0x01 ? intel::Signature::kEcdsaOfBoth : intel::Signature::kRsaOfBoth;
  auto plan = intel::plan(*file, signature);
  if (!plan) {
    base::logError("%s is not firmware this can send: it needs RSA and ECDSA headers, and "
                   "commands that end where the file does and say where to boot.",
                   name.c_str());
    co_return false;
  }
  base::logInfo("%s: sending %s, build %u week %u 20%02u, in %zu fragments.", link.name().c_str(),
                name.c_str(), plan->build, plan->week, plan->year, plan->fragments.size());

  link.downloading(true);
  auto started = now();
  auto downloaded = co_await download(link, *file, *plan);
  std::optional<std::vector<uint8_t>> result;
  if (downloaded) {
    result = co_await vendorEvent(link, kVendorDownloaded, kDownloadWait);
    if (!result) {
      base::logError("%s did not finish checking %s.", link.name().c_str(), name.c_str());
      downloaded = false;
    } else if (!result->empty() && (*result)[0]) {
      base::logError("%s refused %s: result %02x.", link.name().c_str(), name.c_str(),
                     (*result)[0]);
      downloaded = false;
    }
  }
  if (!downloaded) {
    link.downloading(false);
    co_return false;
  }
  auto checked = now();
  base::logInfo("%s: sent %s, %zu bytes, in %llu ms; boot address %08x.", link.name().c_str(),
                name.c_str(), file->size(),
                static_cast<unsigned long long>((checked - started) / 1000), plan->bootAddress);

  auto bootAddress = plan->bootAddress;
  uint8_t reset[8] = {0x00,
                      0x01,
                      0x00,
                      0x01,
                      static_cast<uint8_t>(bootAddress),
                      static_cast<uint8_t>(bootAddress >> 8),
                      static_cast<uint8_t>(bootAddress >> 16),
                      static_cast<uint8_t>(bootAddress >> 24)};
  if (!(co_await link.boot(packet(kReset, reset, sizeof(reset))))) {
    base::logError("%s did not reset to boot %s.", link.name().c_str(), name.c_str());
    link.downloading(false);
    co_return false;
  }
  auto booted = co_await vendorEvent(link, kVendorBooted, kBootWait);
  link.downloading(false);
  if (!booted) {
    base::logError("%s did not boot %s.", link.name().c_str(), name.c_str());
    co_return false;
  }
  auto operational = version.imageType != intel::kImageBootloader;
  if (!(co_await link.booted(operational))) {
    co_return false;
  }
  base::logInfo("%s: %s booted in %llu ms.", link.name().c_str(), name.c_str(),
                static_cast<unsigned long long>((now() - checked) / 1000));
  co_return true;
}

// The drive strength of the controller's link to its radio (BRI), which Linux sets over PCIe from
// the platform's UEFI variable once the intermediate loader runs: for a BlazarI or BlazarIW only
// of CNVi step 1. A machine without the variable has it turned off.
base::Async<bool> setDsbr(IntelLink &link, const intel::Version &version, uint32_t dsbr) {
  auto variant = version.variant();
  if (version.imageType != intel::kImageIntermediate) {
    co_return true;
  }
  if (((variant == kVariantBlazarI) || (variant == kVariantBlazarIW)) &&
      (((version.cnviTop >> 24) & 0xf) != 1)) {
    co_return true;
  }
  uint8_t parameters[2] = {static_cast<uint8_t>(dsbr & 1), static_cast<uint8_t>((dsbr >> 4) & 0xf)};
  base::logInfo("%s: link drive strength %s, %u.", link.name().c_str(),
                parameters[0] ? "set" : "left as it is", parameters[1]);
  co_return (co_await ask(link, kSetDsbr, parameters, sizeof(parameters))).has_value();
}

// A firmware ID names a file, so it must be a plain name.
bool plainName(const std::string &id) {
  return !id.empty() && (id.size() < 32) && std::all_of(id.begin(), id.end(), [](char c) {
    return ((c >= 'a') && (c <= 'z')) || ((c >= 'A') && (c <= 'Z')) || ((c >= '0') && (c <= '9')) ||
           (c == '-') || (c == '_');
  });
}

// The sequence for the controllers that answer Read Version in its TLV form, from Linux's
// btintel_bootloader_setup_tlv: the intermediate loader (IML), the drive strength, then the
// operational firmware the loader names, its device configuration and the event mask. Intel's
// unlocker, which Linux loads first where the file exists, is not in linux-firmware.
base::Async<bool> loadTlv(IntelLink &link, uint32_t dsbr) {
  auto version = co_await readVersion(link);
  if (!version) {
    base::logError("%s did not say what it runs.", link.name().c_str());
    co_return false;
  }
  if (version->platform() != kPlatform) {
    base::logError("%s is not a hardware platform this loads.", link.name().c_str());
    co_return false;
  }
  if ((version->variant() < kVariantBlazarI) || (version->variant() > kVariantLastTlv)) {
    base::logError("%s is hardware variant %02x, which this does not load.", link.name().c_str(),
                   version->variant());
    co_return false;
  }

  if (version->imageType == intel::kImageOperational) {
    base::logInfo("%s: its firmware is already running.", link.name().c_str());
    co_return co_await setEventMask(link);
  }
  if (version->imageType != intel::kImageBootloader) {
    base::logError("%s runs an image this does not know (%02x).", link.name().c_str(),
                   version->imageType);
    co_return false;
  }
  if (version->limitedCce) {
    base::logError("%s acknowledges firmware fragments in a way this does not support.",
                   link.name().c_str());
    co_return false;
  }

  if (!(co_await loadImage(link, *version))) {
    co_return false;
  }
  version = co_await readVersion(link);
  if (!version) {
    co_return false;
  }
  if (!(co_await setDsbr(link, *version, dsbr))) {
    base::logError("%s did not take its link drive strength.", link.name().c_str());
    co_return false;
  }
  if (version->imageType == intel::kImageIntermediate) {
    if (!plainName(version->firmwareId)) {
      base::logError("%s's loader names no firmware this can open.", link.name().c_str());
      co_return false;
    }
    if (!(co_await loadImage(link, *version))) {
      co_return false;
    }
  }

  if (auto ddc = readFile(intel::firmwareName(*version, "ddc"))) {
    if (!(co_await configure(link, *ddc))) {
      base::logWarning("%s did not take its device configuration.", link.name().c_str());
    }
  }
  version = co_await readVersion(link);
  if (!version || (version->imageType != intel::kImageOperational)) {
    base::logError("%s did not come up running its firmware.", link.name().c_str());
    co_return false;
  }
  co_return co_await setEventMask(link);
}
} // namespace

base::Async<bool> loadIntelFirmware(IntelLink &link, const IntelSetup &setup) {
  if (setup.tlv) {
    co_return co_await loadTlv(link, setup.dsbr);
  }
  co_return co_await loadLegacy(link);
}
} // namespace desktop::bluetooth
