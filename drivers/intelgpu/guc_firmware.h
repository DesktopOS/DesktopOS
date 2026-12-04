/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC's and HuC's firmware, and what the GuC reads at start
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "guc_abi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The parts of loading a GuC that are arithmetic on the firmware and the driver's addresses, apart
// from the registers so the host test can check them against what xe wrote on the XPS 13.
namespace desktop::intel_gpu {

// The GuC firmware file, checked as xe's parse_css_header checks it: a CSS header, the code, and
// an RSA signature too large for the scratch registers, which the boot ROM reads from memory.
struct GucFirmware {
  // Null with `why` saying what is wrong.
  static std::optional<GucFirmware> parse(std::vector<uint8_t> bytes, std::string &why);

  const guc::CssHeader &header() const {
    return *reinterpret_cast<const guc::CssHeader *>(bytes.data());
  }
  // What the DMA engine copies into the WOPCM, the header and the code, and where the signature
  // follows them.
  uint32_t transferSize() const { return sizeof(guc::CssHeader) + codeSize; }
  uint32_t signatureOffset() const { return transferSize(); }

  std::vector<uint8_t> bytes;
  uint32_t codeSize = 0;
  uint32_t signatureSize = 0;
  uint32_t version = 0;
  uint32_t submissionVersion = 0;
  uint32_t privateDataSize = 0;
};

// The HuC firmware file, checked as xe's parse_cpd_header checks it: a code partition directory
// whose HUCP.man entry is the manifest holding the version, and whose huc_fw entry is a CSS header,
// the code and the RSA signature, as a GuC image is laid out. The DMA engine copies the header and
// code into the WOPCM, and the GuC reads the signature from memory when asked to authenticate it.
struct HucFirmware {
  // Null with `why` saying what is wrong.
  static std::optional<HucFirmware> parse(std::vector<uint8_t> bytes, std::string &why);

  uint32_t transferSize() const { return sizeof(guc::CssHeader) + codeSize; }
  uint32_t signatureOffset() const { return cssOffset + transferSize(); }

  std::vector<uint8_t> bytes;
  // Where the CSS header is in the file.
  uint32_t cssOffset = 0;
  uint32_t codeSize = 0;
  uint32_t signatureSize = 0;
  // The manifest's release version.
  uint16_t major = 0;
  uint16_t minor = 0;
  uint16_t patch = 0;
};

// The parameters a GuC reads as it starts, before and after its first load. Kept apart from Guc so
// the host test can compare them with what xe wrote.
struct GucParameters {
  uint32_t logAddress = 0;
  uint32_t adsAddress = 0;
  uint16_t deviceId = 0;
  uint8_t revision = 0;
  // The full load's, with the scheduler and SLPC; the minimal one's otherwise.
  bool full = false;
  // The workaround parameter's bits, for the full load (guc_ctl_wa_flags).
  uint32_t workarounds = 0;
  // The verbose log's level, 0 to 3, or none for only the GuC's default entries (xe's guc_log_level
  // of 2 to 5, or 1).
  std::optional<uint32_t> logVerbosity;

  std::array<uint32_t, guc::kParameterCount> values() const;
};

// The ADS's layout in its buffer: the fixed blob, the engines' register lists, the golden contexts,
// the workaround KLVs, the capture lists and the GuC's private data, each from a page boundary as
// xe_guc_ads lays them out, with room for what the full load puts there.
struct AdsLayout {
  explicit AdsLayout(uint32_t privateDataSize);

  static constexpr size_t kRegisterLists = 64 * 1024;
  static constexpr size_t kGoldenContexts = 512 * 1024;
  static constexpr size_t kWorkaroundKlvs = 4096;
  static constexpr size_t kCaptureLists = 64 * 1024;

  size_t registerLists = sizeof(guc::AdsBlob);
  size_t goldenContexts = 0;
  size_t workaroundKlvs = 0;
  size_t captureLists = 0;
  size_t privateData = 0;
  size_t size = 0;
};

// The hardware configuration table: key, length in dwords, values, repeated. Nothing where an
// entry runs past the end.
struct HwconfigEntry {
  uint32_t key;
  std::span<const uint32_t> values;
};
std::optional<std::vector<HwconfigEntry>> parseHwconfig(std::span<const uint32_t> table);
} // namespace desktop::intel_gpu
