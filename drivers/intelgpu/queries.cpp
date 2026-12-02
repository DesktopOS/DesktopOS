/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The xe native context's device queries
 *   Desktop Drivers
 **********************************************************/
#include "queries.h"

#include <bit>
#include <cerrno>
#include <cstring>
#include <drm-uapi/xe_drm.h>

namespace desktop::intel_gpu::xe {
namespace {
// What xe's CONFIG reports that the driver fixes: pages, and 48 bits of address.
constexpr uint64_t kMinimumAlignment = 4096;
constexpr uint64_t kAddressBits = 48;

template <typename T> void append(std::vector<uint8_t> &out, const T &value) {
  auto *bytes = reinterpret_cast<const uint8_t *>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(value));
}

std::vector<uint8_t> config(const Description &description) {
  constexpr uint32_t kParams = DRM_XE_QUERY_CONFIG_MAX_EXEC_QUEUE_PRIORITY + 1;
  std::vector<uint8_t> out;
  append(out, uint32_t{kParams});
  append(out, uint32_t{0});
  // No VRAM, low-latency hint, address mirroring, state cache fix or purging, none of which the
  // protocol carries. The hint that buffers may opt out of compression, where they could be
  // compressed at all.
  uint64_t info[kParams] = {};
  info[DRM_XE_QUERY_CONFIG_REV_AND_DEVICE_ID] =
      (uint64_t{description.revision} << 16) | description.deviceId;
  info[DRM_XE_QUERY_CONFIG_FLAGS] =
      description.compression ? DRM_XE_QUERY_CONFIG_FLAG_HAS_NO_COMPRESSION_HINT : 0;
  info[DRM_XE_QUERY_CONFIG_MIN_ALIGNMENT] = kMinimumAlignment;
  info[DRM_XE_QUERY_CONFIG_VA_BITS] = kAddressBits;
  info[DRM_XE_QUERY_CONFIG_MAX_EXEC_QUEUE_PRIORITY] = description.maxPriority;
  for (auto value : info) {
    append(out, value);
  }
  return out;
}

std::vector<uint8_t> gtList(const Description &description) {
  std::vector<uint8_t> out;
  append(out, uint32_t{2});
  append(out, uint32_t{0});
  for (uint16_t index = 0; index < 2; ++index) {
    const auto &facts = description.facts[index];
    drm_xe_gt gt{};
    gt.type = facts.media ? DRM_XE_QUERY_GT_TYPE_MEDIA : DRM_XE_QUERY_GT_TYPE_MAIN;
    gt.tile_id = 0;
    gt.gt_id = index;
    gt.reference_clock = description.referenceClock;
    gt.near_mem_regions = 1; // system memory, region 0
    gt.far_mem_regions = 0;
    gt.ip_ver_major = static_cast<uint16_t>(facts.version / 100);
    gt.ip_ver_minor = static_cast<uint16_t>(facts.version % 100);
    gt.ip_ver_rev = static_cast<uint16_t>(facts.revision);
    append(out, gt);
  }
  return out;
}

std::vector<uint8_t> engines(const Description &description) {
  std::vector<uint8_t> out;
  append(out, static_cast<uint32_t>(description.engines.size()));
  append(out, uint32_t{0});
  for (const auto &engine : description.engines) {
    drm_xe_engine entry{};
    entry.instance.engine_class = engine.engineClass;
    entry.instance.engine_instance = engine.instance;
    entry.instance.gt_id = engine.gt;
    append(out, entry);
  }
  return out;
}

std::vector<uint8_t> memoryRegions(const Description &description) {
  std::vector<uint8_t> out;
  append(out, uint32_t{1});
  append(out, uint32_t{0});
  drm_xe_mem_region region{};
  region.mem_class = DRM_XE_MEM_REGION_CLASS_SYSMEM;
  region.instance = 0;
  region.min_page_size = kMinimumAlignment;
  region.total_size = description.memoryTotal;
  region.used = description.memoryUsed;
  append(out, region);
  return out;
}

void topologyRecord(std::vector<uint8_t> &out, uint16_t gt, uint16_t type,
                    std::span<const uint8_t> mask) {
  append(out, gt);
  append(out, type);
  append(out, static_cast<uint32_t>(mask.size()));
  out.insert(out.end(), mask.begin(), mask.end());
}

// xe_query's GT_TOPOLOGY: each GT's geometry and compute DSS, the primary GT's L3 banks (from Xe3
// the media GT reports none), and SIMD16 EUs per DSS.
std::vector<uint8_t> topology(const Description &description) {
  std::vector<uint8_t> out;
  for (uint16_t index = 0; index < 2; ++index) {
    const auto &facts = description.facts[index];
    auto geometry = dssMask(facts.geometryDss);
    auto compute = dssMask(facts.computeDss);
    topologyRecord(out, index, DRM_XE_TOPO_DSS_GEOMETRY, geometry);
    topologyRecord(out, index, DRM_XE_TOPO_DSS_COMPUTE, compute);
    if (!facts.media) {
      auto banks = l3Banks(facts);
      std::array<uint8_t, 8> mask{};
      std::memcpy(mask.data(), &banks, sizeof(banks));
      topologyRecord(out, index, DRM_XE_TOPO_L3_BANK, mask);
    }
    std::array<uint8_t, 8> eus{};
    if (!facts.media) {
      std::memcpy(eus.data(), &description.euMask, sizeof(description.euMask));
    }
    topologyRecord(out, index, DRM_XE_TOPO_SIMD16_EU_PER_DSS, eus);
  }
  return out;
}

std::vector<uint8_t> hwconfig(const Description &description) {
  auto bytes = std::as_bytes(description.hwconfig);
  auto *data = reinterpret_cast<const uint8_t *>(bytes.data());
  return {data, data + bytes.size()};
}
} // namespace

std::optional<uint16_t> clientClass(unsigned engineClass) {
  switch (engineClass) {
  case gt::kClassRender:
    return DRM_XE_ENGINE_CLASS_RENDER;
  case gt::kClassCopy:
    return DRM_XE_ENGINE_CLASS_COPY;
  case gt::kClassVideoDecode:
    return DRM_XE_ENGINE_CLASS_VIDEO_DECODE;
  case gt::kClassVideoEnhance:
    return DRM_XE_ENGINE_CLASS_VIDEO_ENHANCE;
  case gt::kClassCompute:
    return DRM_XE_ENGINE_CLASS_COMPUTE;
  default:
    return std::nullopt;
  }
}

std::array<uint8_t, 16> dssMask(const std::array<uint32_t, 3> &registers) {
  std::array<uint8_t, 16> mask{};
  std::memcpy(mask.data(), registers.data(), sizeof(registers));
  return mask;
}

// load_l3_bank_mask for graphics 30: MIRROR_L3BANK_ENABLE's banks repeated for each node
// MIRROR_FUSE3 enables, 32 bits a node.
uint64_t l3Banks(const gt::Facts &facts) {
  uint64_t mask = 0;
  auto nodes = (facts.fuse3 >> 16) & 0xffff;
  for (unsigned node = 0; node < 2; ++node) {
    if (nodes & (1u << node)) {
      mask |= uint64_t{facts.l3BankEnable} << (32 * node);
    }
  }
  return mask;
}

std::optional<std::vector<uint8_t>> answer(const Description &description, uint32_t query,
                                           std::span<const uint8_t> in, int32_t &error) {
  error = 0;
  switch (query) {
  case DRM_XE_DEVICE_QUERY_CONFIG:
    return config(description);
  case DRM_XE_DEVICE_QUERY_GT_LIST:
    return gtList(description);
  case DRM_XE_DEVICE_QUERY_ENGINES:
    return engines(description);
  case DRM_XE_DEVICE_QUERY_MEM_REGIONS:
    return memoryRegions(description);
  case DRM_XE_DEVICE_QUERY_GT_TOPOLOGY:
    return topology(description);
  case DRM_XE_DEVICE_QUERY_HWCONFIG:
    return hwconfig(description);
  case DRM_XE_DEVICE_QUERY_UC_FW_VERSION: {
    drm_xe_query_uc_fw_version version{};
    if (in.size() < sizeof(version)) {
      error = -EINVAL;
      return std::nullopt;
    }
    std::memcpy(&version, in.data(), sizeof(version));
    // The GuC's submission interface, or the HuC's release where it runs, as xe answers.
    uint32_t value = 0;
    if (version.uc_type == XE_QUERY_UC_TYPE_GUC_SUBMISSION) {
      value = description.submissionVersion;
    } else if (version.uc_type == XE_QUERY_UC_TYPE_HUC) {
      value = description.hucVersion;
      if (!value) {
        error = -ENODEV;
        return std::nullopt;
      }
    } else {
      error = -EINVAL;
      return std::nullopt;
    }
    version.branch_ver = 0;
    version.major_ver = value >> 16;
    version.minor_ver = (value >> 8) & 0xff;
    version.patch_ver = value & 0xff;
    std::vector<uint8_t> out;
    append(out, version);
    return out;
  }
  case DRM_XE_DEVICE_QUERY_OA_UNITS:
  case DRM_XE_DEVICE_QUERY_PXP_STATUS:
  case DRM_XE_DEVICE_QUERY_EU_STALL:
    error = -EOPNOTSUPP;
    return std::nullopt;
  default:
    error = -EINVAL;
    return std::nullopt;
  }
}
} // namespace desktop::intel_gpu::xe
