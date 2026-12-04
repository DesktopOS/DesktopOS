/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC's and HuC's firmware, and what the GuC reads at start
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

namespace {
// gsc_cpd_header_v2, gsc_cpd_entry and the start of gsc_manifest_header, as xe's uc_fw_abi.h has
// them.
constexpr uint32_t kCpdMarker = 0x44504324; // "$CPD"
struct [[gnu::packed]] CpdHeader {
  uint32_t marker;
  uint32_t entries;
  uint8_t headerVersion;
  uint8_t entryVersion;
  uint8_t headerLength;
  uint8_t flags;
  uint32_t partitionName;
  uint32_t crc32;
};
struct [[gnu::packed]] CpdEntry {
  char name[12];
  uint32_t offset;
  uint32_t length;
  uint8_t reserved[4];
};
constexpr uint32_t kCpdOffsetMask = (1u << 25) - 1;
struct [[gnu::packed]] ManifestVersion {
  uint32_t headerType;
  uint32_t headerLength;
  uint32_t headerVersion;
  uint32_t flags;
  uint32_t vendor;
  uint32_t date;
  uint32_t size;
  uint32_t headerId;
  uint32_t internalData;
  uint16_t major;
  uint16_t minor;
  uint16_t hotfix;
  uint16_t build;
};

// The offset of the entry named `name`, or 0 where there is none, as xe's entry_offset gives it.
uint32_t entryOffset(const std::vector<uint8_t> &bytes, const CpdHeader &header, const char *name) {
  for (uint32_t index = 0; index < header.entries; ++index) {
    CpdEntry entry;
    std::memcpy(&entry, bytes.data() + header.headerLength + index * sizeof(CpdEntry),
                sizeof(entry));
    if (!std::strncmp(entry.name, name, sizeof(entry.name))) {
      return entry.offset & kCpdOffsetMask;
    }
  }
  return 0;
}
} // namespace

std::optional<HucFirmware> HucFirmware::parse(std::vector<uint8_t> bytes, std::string &why) {
  HucFirmware firmware;
  CpdHeader header;
  if (bytes.size() < sizeof(header)) {
    why = "it is shorter than a code partition directory's header";
    return std::nullopt;
  }
  std::memcpy(&header, bytes.data(), sizeof(header));
  if (header.marker != kCpdMarker) {
    // Older HuCs are a CSS image alone, which no platform this driver knows uses.
    why = "it does not start with a code partition directory";
    return std::nullopt;
  }
  if ((header.headerLength < sizeof(header)) ||
      (header.headerLength + uint64_t{header.entries} * sizeof(CpdEntry) > bytes.size())) {
    why = "its directory does not fit";
    return std::nullopt;
  }
  auto manifest = entryOffset(bytes, header, "HUCP.man");
  if (!manifest || (uint64_t{manifest} + sizeof(ManifestVersion) > bytes.size())) {
    why = "it has no manifest";
    return std::nullopt;
  }
  ManifestVersion version;
  std::memcpy(&version, bytes.data() + manifest, sizeof(version));
  firmware.major = version.major;
  firmware.minor = version.minor;
  firmware.patch = version.hotfix;

  firmware.cssOffset = entryOffset(bytes, header, "huc_fw");
  if (!firmware.cssOffset ||
      (uint64_t{firmware.cssOffset} + sizeof(guc::CssHeader) > bytes.size())) {
    why = "it has no code";
    return std::nullopt;
  }
  guc::CssHeader css;
  std::memcpy(&css, bytes.data() + firmware.cssOffset, sizeof(css));
  auto headerBytes = (uint64_t{css.headerSizeDwords} - css.keySizeDwords - css.modulusSizeDwords -
                      css.exponentSizeDwords) *
                     4;
  if ((headerBytes != sizeof(guc::CssHeader)) || (css.sizeDwords < css.headerSizeDwords)) {
    why = "its code's header's sizes do not add up";
    return std::nullopt;
  }
  firmware.codeSize = (css.sizeDwords - css.headerSizeDwords) * 4;
  firmware.signatureSize = css.keySizeDwords * 4;
  if (uint64_t{firmware.signatureOffset()} + firmware.signatureSize > bytes.size()) {
    why = "it is shorter than its code and signature";
    return std::nullopt;
  }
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
  values[guc::kParameterWorkarounds] = full ? workarounds : 0;
  values[guc::kParameterFeatures] = full ? guc::kFeatureSlpc | guc::kFeatureLiteRestore : 0;
  values[guc::kParameterDebug] =
      logVerbosity ? guc::debugLogVerbosity(*logVerbosity) : guc::kDebugLogDisabled;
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
