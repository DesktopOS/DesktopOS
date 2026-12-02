/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The xe native context's device queries
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt_setup.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// The answers to DRM_XE_DEVICE_QUERY_* that describe the device rather than read it, laid out as
// xe lays them out (drm-uapi/xe_drm.h), so Mesa reads them as it reads xe's. Kept pure, so
// gt_test.cpp can compare them with what xe answered on the XPS 13. ENGINE_CYCLES reads the
// engine's timestamp, so the native context answers it itself.
namespace desktop::intel_gpu::xe {

// An engine as a client may submit to it: xe's class (DRM_XE_ENGINE_CLASS_*), the engine's
// number among its class's (its logical instance), and its GT.
struct ClientEngine {
  uint16_t engineClass;
  uint16_t instance;
  uint16_t gt;
};

// xe's class for one of the driver's engine classes (gt::kClass*), or nothing for one clients
// cannot use.
std::optional<uint16_t> clientClass(unsigned engineClass);

struct Description {
  uint16_t deviceId = 0;
  uint8_t revision = 0;
  // The GT timestamp's frequency in Hz.
  uint32_t referenceClock = 0;
  // The primary GT's facts, then the media GT's, and the primary GT's EUs per DSS
  // (XELP_EU_ENABLE, a SIMD16 EU a bit from Xe2).
  std::array<gt::Facts, 2> facts;
  uint32_t euMask = 0;
  std::vector<ClientEngine> engines;
  // System memory as the asking context may use it: what it may hold, and holds.
  uint64_t memoryTotal = 0;
  uint64_t memoryUsed = 0;
  // The primary GT's hardware configuration table, as the GuC gave it.
  std::span<const uint32_t> hwconfig;
  // The GuC's submission interface version, major << 16 | minor << 8 | patch.
  uint32_t submissionVersion = 0;
  // The HuC's release version, the same way, where it runs; 0 where it does not.
  uint32_t hucVersion = 0;
  // The highest exec queue priority the asking client may set (DRM_XE_EXEC_QUEUE_PRIORITY_*).
  uint32_t maxPriority = 0;
  // Whether memory may be compressed, so that buffers may be made with
  // DRM_XE_GEM_CREATE_FLAG_NO_COMPRESSION to say they never will be.
  bool compression = false;
};

// The answer to `query` with input `in`, or nothing with `error` a negative errno: -EINVAL for a
// query xe does not have or input that is short, -ENODEV for firmware the driver does not run, and
// -EOPNOTSUPP for observation (OA_UNITS, EU_STALL) and PXP_STATUS, which the driver does not
// offer.
std::optional<std::vector<uint8_t>> answer(const Description &description, uint32_t query,
                                           std::span<const uint8_t> in, int32_t &error);

// The 16-byte DSS masks and 8-byte L3 bank and EU masks GT_TOPOLOGY gives, from a GT's facts.
std::array<uint8_t, 16> dssMask(const std::array<uint32_t, 3> &registers);
uint64_t l3Banks(const gt::Facts &facts);
} // namespace desktop::intel_gpu::xe
