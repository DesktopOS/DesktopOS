/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC's firmware and what it reads at start
 *   Desktop Drivers
 **********************************************************/
#include "guc_firmware.h"

#include <cstring>

namespace desktop::intel_gpu {
namespace {
constexpr size_t kPage = 0x1000;
constexpr size_t pageAlign(size_t size) { return (size + kPage - 1) & ~(kPage - 1); }

// The oldest GuC xe loads.
constexpr uint32_t kOldestVersion = (70u << 16) | (29u << 8) | 2u;
} // namespace

std::optional<GucFirmware> GucFirmware::parse(std::vector<uint8_t> bytes, std::string &why) {
  GucFirmware firmware;
  if (bytes.size() < sizeof(guc::CssHeader)) {
    why = "it is shorter than its header";
    return std::nullopt;
  }
  guc::CssHeader css;
  std::memcpy(&css, bytes.data(), sizeof(css));
  auto headerBytes = (uint64_t{css.headerSizeDwords} - css.keySizeDwords - css.modulusSizeDwords -
                      css.exponentSizeDwords) *
                     4;
  if (headerBytes != sizeof(guc::CssHeader)) {
    why = "its header's sizes do not add up";
    return std::nullopt;
  }
  if (css.sizeDwords < css.headerSizeDwords) {
    why = "it is smaller than its header says";
    return std::nullopt;
  }
  firmware.codeSize = (css.sizeDwords - css.headerSizeDwords) * 4;
  firmware.signatureSize = css.keySizeDwords * 4;
  if (uint64_t{sizeof(guc::CssHeader)} + firmware.codeSize + firmware.signatureSize >
      bytes.size()) {
    why = "it is shorter than its header, code and signature";
    return std::nullopt;
  }
  if (firmware.signatureSize <= 256) {
    // A key this small goes to the scratch registers, which no GuC this driver loads uses.
    why = "its signature is for the scratch registers, which this GuC does not read";
    return std::nullopt;
  }
  firmware.version = css.softwareVersion & 0xffffff;
  if (firmware.version < kOldestVersion) {
    why = "it is older than 70.29.2";
    return std::nullopt;
  }
  firmware.submissionVersion = css.submissionVersion & 0xffffff;
  firmware.privateDataSize = css.privateDataSize;
  firmware.bytes = std::move(bytes);
  return firmware;
}

std::array<uint32_t, guc::kParameterCount> GucParameters::values() const {
  std::array<uint32_t, guc::kParameterCount> values{};
  values[guc::kParameterLog] = (logAddress & ~uint32_t{0xfff}) | guc::kLogValid |
                               guc::kLogNotifyOnHalfFull | guc::kLogCaptureInMegabytes |
                               guc::logCrashDump(guc::kLogCrashDump / kPage - 1) |
                               guc::logEventData(guc::kLogEventData / kPage - 1) |
                               guc::logStateCapture(guc::kLogStateCapture / (1024 * 1024) - 1);
  values[guc::kParameterWorkarounds] = (full && compute) ? guc::kWorkaroundDualQueue : 0;
  values[guc::kParameterFeatures] = full ? guc::kFeatureSlpc | guc::kFeatureLiteRestore : 0;
  values[guc::kParameterDebug] = guc::kDebugLogDisabled;
  values[guc::kParameterAds] = guc::adsParameter(adsAddress);
  values[guc::kParameterDevice] = (uint32_t{deviceId} << 16) | revision;
  return values;
}

AdsLayout::AdsLayout(uint32_t privateDataSize) {
  goldenContexts = pageAlign(registerLists + kRegisterLists);
  workaroundKlvs = pageAlign(goldenContexts + kGoldenContexts);
  captureLists = pageAlign(workaroundKlvs + kWorkaroundKlvs);
  privateData = pageAlign(captureLists + kCaptureLists);
  size = privateData + pageAlign(privateDataSize);
}

std::optional<std::vector<HwconfigEntry>> parseHwconfig(std::span<const uint32_t> table) {
  std::vector<HwconfigEntry> entries;
  size_t at = 0;
  while (at + 3 <= table.size()) {
    auto key = table[at++];
    auto length = table[at++];
    if (at + length > table.size()) {
      return std::nullopt;
    }
    entries.push_back({key, table.subspan(at, length)});
    at += length;
  }
  if (at != table.size()) {
    return std::nullopt;
  }
  return entries;
}
} // namespace desktop::intel_gpu
