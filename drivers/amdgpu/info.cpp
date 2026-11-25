/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU device description
 *   Desktop Drivers
 **********************************************************/
#include "info.h"
#include "smu.h"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace desktop::amdgpu {
namespace {

// amdgpu_drm.h's family for the Raven family.
constexpr uint32_t kFamilyRaven = 142;

// The amdgpu kernel interface version virglrenderer reports in the capset: the one Linux 7.2
// reported on the laptop (README.md, Reference data). Mesa gates features on it.
constexpr uint32_t kDrmMajor = 3;
constexpr uint32_t kDrmMinor = 64;

// The graphics block's IP versions: the block amdgpu registers (gfx_v9_0_ip_block, 9.0) and the
// hardware's, GC 9.1.0, which HW_IP_INFO reports as ip_discovery_version. SDMA likewise is
// sdma_v4_0 on SDMA 4.1.0.
constexpr uint32_t kGfxBlockMajor = 9;
constexpr uint32_t kGfxBlockMinor = 0;
constexpr uint32_t kGfxDiscoveryVersion = 0x090100;
constexpr uint32_t kSdmaBlockMajor = 4;
constexpr uint32_t kSdmaBlockMinor = 0;
constexpr uint32_t kSdmaDiscoveryVersion = 0x040100;
// And the video engine: vcn_v1_0_ip_block (1.0) on UVD 1.0.0, which amdgpu reports for Raven and
// Picasso, and for the JPEG decoder, which is part of it on this chip.
constexpr uint32_t kVcnBlockMajor = 1;
constexpr uint32_t kVcnBlockMinor = 0;
constexpr uint32_t kVcnDiscoveryVersion = 0x010000;

// What the video engine decodes and encodes, as soc15_query_video_codecs answers for UVD 1.0.0
// (rv_video_codecs_decode and vega_video_codecs_encode): by AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX, the
// largest frame and the highest level, zero where amdgpu gives none.
struct VideoCodec {
  uint32_t index;
  uint32_t width;
  uint32_t height;
  uint32_t level;
};
constexpr VideoCodec kDecodeCodecs[] = {
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG2, 1920, 1088, 3},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG4, 1920, 1088, 5},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG4_AVC, 4096, 4096, 52},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_VC1, 1920, 1088, 4},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_HEVC, 4096, 4096, 186},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_JPEG, 8192, 8192, 0},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_VP9, 4096, 4096, 0},
};
constexpr VideoCodec kEncodeCodecs[] = {
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_MPEG4_AVC, 4096, 4096, 0},
    {AMDGPU_INFO_VIDEO_CAPS_CODEC_IDX_HEVC, 4096, 4096, 0},
};

// gfx_v9_0_gpu_early_init's and gfx_v9_0_gfx_ring_init's constants for GC 9.1.
constexpr uint32_t kHwContexts = 8;
constexpr uint32_t kCeRamSize = 0x8000;

// The APU's always-on CUs per shader array (gfx_v9_0_init_always_on_cu_mask).
constexpr uint32_t kAlwaysOnCus = 4;

// soc15_get_xclk on MP1 10.0: a quarter of the 100 MHz reference clock, which amdgpu reads from
// the VBIOS. Every Raven-family part uses the same reference.
constexpr uint32_t kCounterFrequencyKhz = 25000;

// GMC 9's fragment size on Raven (amdgpu_vm_adjust_size's default of 9, 2 MB) and page size.
constexpr uint32_t kFragmentSize = 2u << 20;
constexpr uint32_t kGpuPage = 4096;

// The register a client may read through AMDGPU_INFO_READ_MMR_REG, by its dword offset from the
// start of the register BAR, which is how the request names it. amdgpu allows a longer list
// (soc15_allowed_read_registers); ac_query_gpu_info reads only this one.
constexpr uint32_t kGbAddrConfigIndex = 0x2000 + 0x063e;

// Copies as much of an answer as the client asked for, as amdgpu copies min(return_size, sizeof).
template <typename T> void copyOut(std::span<uint8_t> out, const T &value) {
  memcpy(out.data(), &value, std::min(out.size(), sizeof(value)));
}

uint32_t createBitmask(uint32_t bits) { return (bits >= 32) ? ~0u : ((1u << bits) - 1); }

// GRBM_GFX_INDEX selecting one shader engine and array with instance broadcast, and everything.
uint32_t selectIndex(uint32_t engine, uint32_t array) {
  return (1u << 30) | (engine << 16) | (array << 8);
}
constexpr uint32_t kBroadcastAll = (1u << 31) | (1u << 30) | (1u << 29);

// CC_GC_SHADER_ARRAY_CONFIG.INACTIVE_CUS and CC_RB_BACKEND_DISABLE.BACKEND_DISABLE.
constexpr uint32_t kInactiveCusMask = 0xffff0000;
constexpr unsigned kInactiveCusShift = 16;
constexpr uint32_t kBackendDisableMask = 0x00ff0000;
constexpr unsigned kBackendDisableShift = 16;
} // namespace

std::optional<ShaderLayout> ShaderLayout::parse(const Firmware &file) {
  // gpu_info_firmware_v1_0, whose table is the file's ucode.
  auto table = file.ucode();
  if ((file.headerMajor() != 1) || (table.size() < 12 * 4)) {
    return std::nullopt;
  }
  auto word = [&](size_t index) {
    uint32_t value = 0;
    memcpy(&value, table.data() + index * 4, 4);
    return value;
  };
  ShaderLayout layout;
  layout.shaderEngines = word(0);
  layout.cusPerShaderArray = word(1);
  layout.shaderArraysPerEngine = word(2);
  layout.backendsPerEngine = word(3);
  layout.textureChannelCaches = word(4);
  layout.gprs = word(5);
  layout.maxGsThreads = word(6);
  layout.gsTableDepth = word(7);
  layout.gsPrimBufferDepth = word(8);
  layout.parameterCacheDepth = word(9);
  layout.doubleOffchipLdsBuffer = word(10);
  layout.waveSize = word(11);
  if (!layout.shaderEngines || (layout.shaderEngines > 4) || !layout.shaderArraysPerEngine ||
      (layout.shaderArraysPerEngine > 4) || !layout.cusPerShaderArray ||
      (layout.cusPerShaderArray > 16) ||
      (layout.backendsPerEngine < layout.shaderArraysPerEngine)) {
    return std::nullopt;
  }
  return layout;
}

void readShaderHarvest(const Mmio &mmio, DeviceFacts &facts) {
  const auto &layout = facts.layout;
  auto cuMask = createBitmask(layout.cusPerShaderArray);
  auto backendsPerArray = layout.backendsPerEngine / layout.shaderArraysPerEngine;
  auto backendMask = createBitmask(backendsPerArray);

  facts.activeCus = 0;
  facts.alwaysOnMask = 0;
  facts.enabledBackends = 0;
  for (uint32_t engine = 0; engine < layout.shaderEngines; ++engine) {
    for (uint32_t array = 0; array < layout.shaderArraysPerEngine; ++array) {
      mmio.write(kGcGrbmGfxIndex, selectIndex(engine, array));
      auto inactive =
          (mmio.read(kGcCcGcShaderArrayConfig) | mmio.read(kGcGcUserShaderArrayConfig)) &
          kInactiveCusMask;
      auto bitmap = ~(inactive >> kInactiveCusShift) & cuMask;
      auto disabled = (mmio.read(kGcCcRbBackendDisable) | mmio.read(kGcGcUserRbBackendDisable)) &
                      kBackendDisableMask;
      auto backends = ~(disabled >> kBackendDisableShift) & backendMask;

      // gfx_v9_0_get_cu_info counts every active CU as always on, up to a shader array's worth;
      // gfx_v9_0_init_always_on_cu_mask then records only an APU's first four per array.
      uint32_t alwaysOn = 0;
      uint32_t counted = 0;
      for (uint32_t cu = 0; cu < layout.cusPerShaderArray; ++cu) {
        if ((bitmap & (1u << cu)) && (counted++ < kAlwaysOnCus)) {
          alwaysOn |= 1u << cu;
        }
      }
      facts.cuBitmap[engine % 4][array + engine / 4] = bitmap;
      facts.alwaysOnBitmap[engine % 4][array + engine / 4] = alwaysOn;
      facts.activeCus += std::popcount(bitmap);
      if ((engine < 2) && (array < 2)) {
        facts.alwaysOnMask |= bitmap << (engine * 16 + array * 8);
      }
      facts.enabledBackends |=
          backends << ((engine * layout.shaderArraysPerEngine + array) * backendsPerArray);
    }
  }
  mmio.write(kGcGrbmGfxIndex, kBroadcastAll);
}

std::string marketingName(const std::string &table, uint16_t device, uint8_t revision) {
  // libdrm's amdgpu_parse_asic_ids: "device,\trevision,\tname" lines in hex, after a version line,
  // with '#' comments; the first match wins.
  size_t start = 0;
  while (start < table.size()) {
    auto end = table.find('\n', start);
    if (end == std::string::npos) {
      end = table.size();
    }
    auto line = table.substr(start, end - start);
    start = end + 1;
    if (line.empty() || (line[0] == '#')) {
      continue;
    }
    unsigned lineDevice = 0;
    unsigned lineRevision = 0;
    int consumed = 0;
    if ((sscanf(line.c_str(), "%x,\t%x,\t%n", &lineDevice, &lineRevision, &consumed) == 2) &&
        consumed && (lineDevice == device) && (lineRevision == revision)) {
      return line.substr(static_cast<size_t>(consumed));
    }
  }
  return {};
}

std::vector<uint8_t> DeviceInfo::capset() const {
  virgl_renderer_capset_drm capset{};
  capset.version_major = kDrmMajor;
  capset.version_minor = kDrmMinor;
  capset.context_type = VIRTGPU_DRM_CONTEXT_AMDGPU;

  auto &amdgpu = capset.u.amdgpu;
  // amdgpu_query_sw_info's address32_hi: the high VA range's upper half, where 32-bit addresses
  // live (amdgpu_device_initialize).
  amdgpu.address32_hi = static_cast<uint32_t>(kVaHoleEnd >> 32);
  amdgpu.has_vm_always_valid = 1;
  // amdgpu_query_buffer_size_alignment: the fragment size for local memory, a page for system.
  amdgpu.alignments.size_local = kFragmentSize;
  amdgpu.alignments.size_remote = kGpuPage;

  // amdgpu_query_gpu_info, as libdrm fills it from DEV_INFO and GB_ADDR_CONFIG on GFX9.
  auto device = deviceInfo();
  auto &gpu = amdgpu.gpu_info;
  gpu.asic_id = device.device_id;
  gpu.chip_rev = device.chip_rev;
  gpu.chip_external_rev = device.external_rev;
  gpu.family_id = device.family;
  gpu.ids_flags = device.ids_flags;
  gpu.max_engine_clk = device.max_engine_clock;
  gpu.max_memory_clk = device.max_memory_clock;
  gpu.num_shader_engines = device.num_shader_engines;
  gpu.num_shader_arrays_per_engine = device.num_shader_arrays_per_engine;
  gpu.num_hw_gfx_contexts = device.num_hw_gfx_contexts;
  gpu.rb_pipes = device.num_rb_pipes;
  gpu.enabled_rb_pipes_mask = device.enabled_rb_pipes_mask;
  gpu.gpu_counter_freq = device.gpu_counter_freq;
  gpu.gb_addr_cfg = facts_.gbAddrConfig;
  gpu.cu_active_number = device.cu_active_number;
  gpu.cu_ao_mask = device.cu_ao_mask;
  memcpy(gpu.cu_bitmap, device.cu_bitmap, sizeof(gpu.cu_bitmap));
  gpu.vram_type = device.vram_type;
  gpu.vram_bit_width = device.vram_bit_width;
  gpu.ce_ram_size = device.ce_ram_size;
  gpu.vce_harvest_config = device.vce_harvest_config;
  gpu.pci_rev_id = device.pci_rev;

  strncpy(amdgpu.marketing_name, facts_.marketingName.c_str(), sizeof(amdgpu.marketing_name) - 1);

  std::vector<uint8_t> bytes(sizeof(capset));
  memcpy(bytes.data(), &capset, sizeof(capset));
  return bytes;
}

drm_amdgpu_info_device DeviceInfo::deviceInfo() const {
  const auto &layout = facts_.layout;
  drm_amdgpu_info_device info{};
  info.device_id = facts_.device;
  info.chip_rev = facts_.chipRevision;
  info.external_rev = facts_.externalRevision;
  info.pci_rev = facts_.pciRevision;
  info.family = kFamilyRaven;
  info.num_shader_engines = layout.shaderEngines;
  info.num_shader_arrays_per_engine = layout.shaderArraysPerEngine;
  info.gpu_counter_freq = kCounterFrequencyKhz;
  info.max_engine_clock = facts_.maxEngineClock;
  info.min_engine_clock = facts_.minEngineClock;
  info.cu_active_number = facts_.activeCus;
  info.cu_ao_mask = facts_.alwaysOnMask;
  memcpy(info.cu_bitmap, facts_.cuBitmap, sizeof(info.cu_bitmap));
  memcpy(info.cu_ao_bitmap, facts_.alwaysOnBitmap, sizeof(info.cu_ao_bitmap));
  info.enabled_rb_pipes_mask = facts_.enabledBackends;
  info.num_rb_pipes = layout.backendsPerEngine * layout.shaderEngines;
  info.num_hw_gfx_contexts = kHwContexts;
  info.pcie_gen = facts_.pcieGen;
  info.pcie_num_lanes = facts_.pcieLanes;
  // An APU. Unlike amdgpu, no TMZ (the driver has no secure memory) and no gang submission (a
  // submission names one ring).
  info.ids_flags = AMDGPU_IDS_FLAGS_FUSION;

  auto size = kVaSize - kVaReservedTop;
  info.virtual_address_offset = kVaReservedBottom;
  info.virtual_address_max = std::min(size, kVaHoleStart);
  info.high_va_offset = kVaHoleEnd;
  info.high_va_max = kVaHoleEnd | size;
  info.virtual_address_alignment = kGpuPage;
  info.pte_fragment_size = kFragmentSize;
  info.gart_page_size = kGpuPage;
  info.ce_ram_size = kCeRamSize;
  info.gc_double_offchip_lds_buf = layout.doubleOffchipLdsBuffer;
  info.wave_front_size = layout.waveSize;
  info.num_shader_visible_vgprs = layout.gprs;
  info.num_cu_per_sh = layout.cusPerShaderArray;
  info.num_tcc_blocks = layout.textureChannelCaches;
  info.gs_vgt_table_depth = layout.gsTableDepth;
  info.gs_prim_buffer_depth = layout.gsPrimBufferDepth;
  info.max_gs_waves_per_vgt = layout.maxGsThreads;
  return info;
}

int32_t DeviceInfo::hardwareIp(uint32_t type, drm_amdgpu_info_hw_ip &ip) const {
  // amdgpu_hw_ip_info. The graphics ring and one compute queue are offered, and with the video
  // engine its decode ring and two encode rings; SDMA runs but carries no client work, and nor
  // does the JPEG decoder, so they are reported with no rings, as amdgpu reports a block whose
  // rings are not ready. Blocks the driver does not start are absent, which amdgpu answers with
  // zeros.
  ip = {};
  switch (type) {
  case AMDGPU_HW_IP_GFX:
  case AMDGPU_HW_IP_COMPUTE:
    ip.hw_ip_version_major = kGfxBlockMajor;
    ip.hw_ip_version_minor = kGfxBlockMinor;
    ip.ip_discovery_version = kGfxDiscoveryVersion;
    ip.ib_start_alignment = 32;
    ip.ib_size_alignment = 32;
    ip.available_rings = 1;
    return 0;
  case AMDGPU_HW_IP_DMA:
    ip.hw_ip_version_major = kSdmaBlockMajor;
    ip.hw_ip_version_minor = kSdmaBlockMinor;
    ip.ip_discovery_version = kSdmaDiscoveryVersion;
    ip.ib_start_alignment = 256;
    ip.ib_size_alignment = 4;
    return 0;
  case AMDGPU_HW_IP_VCN_DEC:
  case AMDGPU_HW_IP_VCN_ENC:
  case AMDGPU_HW_IP_VCN_JPEG:
    if (!facts_.video) {
      return 0;
    }
    ip.hw_ip_version_major = kVcnBlockMajor;
    ip.hw_ip_version_minor = kVcnBlockMinor;
    ip.ip_discovery_version = kVcnDiscoveryVersion;
    ip.ib_start_alignment = 256;
    ip.ib_size_alignment = (type == AMDGPU_HW_IP_VCN_ENC) ? 4 : 64;
    ip.available_rings = (type == AMDGPU_HW_IP_VCN_DEC) ? 1u
                         : (type == AMDGPU_HW_IP_VCN_ENC && facts_.videoEncode)
                             ? (1u << kVideoEncodeRings) - 1
                             : 0u;
    return 0;
  default:
    return (type < AMDGPU_HW_IP_NUM) ? 0 : -EINVAL;
  }
}

uint64_t DeviceInfo::clock() const {
  // gfx_v9_0_get_gpu_clock_counter on GC 9.1: the RLC captures the count, then it is read.
  mmio_.write(kGcRlcCaptureGpuClockCount, 1);
  return uint64_t{mmio_.read(kGcRlcGpuClockCountLsb)} |
         (uint64_t{mmio_.read(kGcRlcGpuClockCountMsb)} << 32);
}

void DeviceInfo::heaps(const MemoryReport &memory, amdgpu_heap_info &vram,
                       amdgpu_heap_info &visible, amdgpu_heap_info &gtt) const {
  // amdgpu_query_heap_info over the answers below. Every byte of the carve-out is CPU-visible.
  vram = {memory.vramLimit, memory.vramUsed, memory.vramLimit};
  visible = vram;
  gtt = {memory.gttLimit, memory.gttUsed, memory.vramLimit};
}

int32_t DeviceInfo::answer(const drm_amdgpu_info &request, std::span<uint8_t> out,
                           const MemoryReport &memory, const FaultReport &fault) const {
  if (out.empty()) {
    return -EINVAL;
  }

  switch (request.query) {
  case AMDGPU_INFO_ACCEL_WORKING:
    copyOut(out, uint32_t{1});
    return 0;

  case AMDGPU_INFO_DEV_INFO:
    copyOut(out, deviceInfo());
    return 0;

  case AMDGPU_INFO_HW_IP_INFO: {
    if (request.query_hw_ip.ip_instance >= AMDGPU_HW_IP_INSTANCE_MAX_COUNT) {
      return -EINVAL;
    }
    drm_amdgpu_info_hw_ip ip;
    auto result = hardwareIp(request.query_hw_ip.type, ip);
    if (!result) {
      copyOut(out, ip);
    }
    return result;
  }

  case AMDGPU_INFO_HW_IP_COUNT: {
    // One instance of each block the driver started; others are not there.
    auto type = request.query_hw_ip.type;
    auto video = (type == AMDGPU_HW_IP_VCN_DEC) || (type == AMDGPU_HW_IP_VCN_ENC) ||
                 (type == AMDGPU_HW_IP_VCN_JPEG);
    if ((type != AMDGPU_HW_IP_GFX) && (type != AMDGPU_HW_IP_COMPUTE) &&
        (type != AMDGPU_HW_IP_DMA) && !(video && facts_.video)) {
      return -EINVAL;
    }
    if ((type == AMDGPU_HW_IP_VCN_ENC) && !facts_.videoEncode) {
      return -EINVAL;
    }
    copyOut(out, uint32_t{1});
    return 0;
  }

  case AMDGPU_INFO_FW_VERSION: {
    // amdgpu_firmware_info. Firmware the driver does not load reports zeros, as amdgpu reports
    // blocks it has no firmware for.
    const auto &query = request.query_fw;
    if (query.ip_instance) {
      return -EINVAL;
    }
    drm_amdgpu_info_firmware firmware{};
    switch (query.fw_type) {
    case AMDGPU_INFO_FW_GFX_MEC:
      if (query.index > 1) {
        return -EINVAL;
      }
      if (query.index == 1) {
        firmware = {facts_.mec2.version, facts_.mec2.feature};
        break;
      }
      [[fallthrough]];
    case AMDGPU_INFO_FW_VCE:
    case AMDGPU_INFO_FW_UVD:
    case AMDGPU_INFO_FW_GMC:
    case AMDGPU_INFO_FW_GFX_ME:
    case AMDGPU_INFO_FW_GFX_PFP:
    case AMDGPU_INFO_FW_GFX_CE:
    case AMDGPU_INFO_FW_GFX_RLC:
    case AMDGPU_INFO_FW_SMC:
    case AMDGPU_INFO_FW_SOS:
    case AMDGPU_INFO_FW_ASD:
    case AMDGPU_INFO_FW_VCN:
    case AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_CNTL:
    case AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_GPM_MEM:
    case AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_SRM_MEM:
    case AMDGPU_INFO_FW_DMCU:
    case AMDGPU_INFO_FW_DMCUB:
    case AMDGPU_INFO_FW_TOC:
    case AMDGPU_INFO_FW_CAP:
    case AMDGPU_INFO_FW_GFX_RLCP:
    case AMDGPU_INFO_FW_GFX_RLCV:
    case AMDGPU_INFO_FW_MES_KIQ:
    case AMDGPU_INFO_FW_MES:
    case AMDGPU_INFO_FW_IMU:
    case AMDGPU_INFO_FW_VPE: {
      auto found = facts_.firmware.find(query.fw_type);
      if (found != facts_.firmware.end()) {
        firmware = {found->second.version, found->second.feature};
      }
      break;
    }
    case AMDGPU_INFO_FW_SDMA:
      if (query.index) {
        return -EINVAL;
      }
      if (auto found = facts_.firmware.find(query.fw_type); found != facts_.firmware.end()) {
        firmware = {found->second.version, found->second.feature};
      }
      break;
    default:
      return -EINVAL;
    }
    copyOut(out, firmware);
    return 0;
  }

  case AMDGPU_INFO_TIMESTAMP:
    copyOut(out, clock());
    return 0;

  case AMDGPU_INFO_NUM_BYTES_MOVED:
  case AMDGPU_INFO_NUM_EVICTIONS:
  case AMDGPU_INFO_NUM_VRAM_CPU_PAGE_FAULTS:
    // Buffers never move, so none of these happen.
    copyOut(out, uint64_t{0});
    return 0;

  case AMDGPU_INFO_VRAM_USAGE:
  case AMDGPU_INFO_VIS_VRAM_USAGE:
    copyOut(out, memory.vramUsed);
    return 0;

  case AMDGPU_INFO_GTT_USAGE:
    copyOut(out, memory.gttUsed);
    return 0;

  case AMDGPU_INFO_VRAM_GTT: {
    drm_amdgpu_info_vram_gtt sizes{};
    sizes.vram_size = memory.vramLimit;
    sizes.vram_cpu_accessible_size = memory.vramLimit;
    sizes.gtt_size = memory.gttLimit;
    copyOut(out, sizes);
    return 0;
  }

  case AMDGPU_INFO_MEMORY: {
    // amdgpu's formula, over what the client may take: nothing is pinned, and a quarter is held
    // back from the largest allocation. amdgpu's VRAM total is the whole carve-out, but Mesa sizes
    // its heaps by the total, so it is what the client may take, as the other figures are.
    drm_amdgpu_memory_info heaps{};
    heaps.vram.total_heap_size = memory.vramLimit;
    heaps.vram.usable_heap_size = memory.vramLimit;
    heaps.vram.heap_usage = memory.vramUsed;
    heaps.vram.max_allocation = memory.vramLimit * 3 / 4;
    heaps.cpu_accessible_vram = heaps.vram;
    heaps.gtt.total_heap_size = memory.gttLimit;
    heaps.gtt.usable_heap_size = memory.gttLimit;
    heaps.gtt.heap_usage = memory.gttUsed;
    heaps.gtt.max_allocation = memory.gttLimit * 3 / 4;
    copyOut(out, heaps);
    return 0;
  }

  case AMDGPU_INFO_READ_MMR_REG: {
    const auto &read = request.read_mmr_reg;
    if ((read.dword_offset != kGbAddrConfigIndex) || (read.count != 1)) {
      return -EFAULT;
    }

    // The value read once the golden settings were written, as soc15_get_register_value answers
    // from adev->gfx.config rather than the register. Read live, a VA-API client that started
    // while the engine was idle was told a pipe interleave other than 256 bytes, which
    // ac_fill_tiling_info asserts on; GFXOFF having the engine off is the likely cause.
    copyOut(out, facts_.gbAddrConfig);
    return 0;
  }

  case AMDGPU_INFO_MAX_IBS: {
    uint32_t counts[AMDGPU_HW_IP_NUM] = {};
    counts[AMDGPU_HW_IP_GFX] = kMaxIndirectBuffers;
    counts[AMDGPU_HW_IP_COMPUTE] = kMaxIndirectBuffers;
    if (facts_.video) {
      counts[AMDGPU_HW_IP_VCN_DEC] = kMaxIndirectBuffers;
    }
    if (facts_.videoEncode) {
      counts[AMDGPU_HW_IP_VCN_ENC] = kMaxIndirectBuffers;
    }
    copyOut(out, counts);
    return 0;
  }

  case AMDGPU_INFO_GPUVM_FAULT: {
    drm_amdgpu_info_gpuvm_fault answer{};
    answer.addr = fault.address;
    answer.status = fault.status;
    answer.vmhub = fault.hub;
    copyOut(out, answer);
    return 0;
  }

  case AMDGPU_INFO_SENSOR: {
    // amdgpu_info_ioctl over smu10_read_sensor: the clocks the SMU is running the graphics engine
    // and the data fabric at, in MHz, which it answers in MHz already. Only these two: the others
    // need the SMU's metrics table. ENOENT, as for amdgpu without power management, when the SMU
    // did not answer at bring-up.
    if (!facts_.maxEngineClock) {
      return -ENOENT;
    }
    uint16_t message = 0;
    switch (request.sensor_info.type) {
    case AMDGPU_INFO_SENSOR_GFX_SCLK:
      message = smu10::kGetGfxclkFrequency;
      break;
    case AMDGPU_INFO_SENSOR_GFX_MCLK:
      message = smu10::kGetFclkFrequency;
      break;
    default:
      return -EINVAL;
    }
    auto reply = Smu(mmio_).send(message);
    if (!reply.ok()) {
      return -EINVAL;
    }
    copyOut(out, reply.value);
    return 0;
  }

  case AMDGPU_INFO_VIDEO_CAPS: {
    // amdgpu_info_ioctl's answer from the tables above, each frame's largest size in pixels its
    // width times its height.
    if (!facts_.video) {
      return -EINVAL;
    }
    std::span<const VideoCodec> codecs;
    switch (request.video_cap.type) {
    case AMDGPU_INFO_VIDEO_CAPS_DECODE:
      codecs = kDecodeCodecs;
      break;
    case AMDGPU_INFO_VIDEO_CAPS_ENCODE:
      // An engine decoding alone encodes nothing.
      if (facts_.videoEncode) {
        codecs = kEncodeCodecs;
      }
      break;
    default:
      return -EINVAL;
    }
    drm_amdgpu_info_video_caps caps{};
    for (const auto &codec : codecs) {
      auto &entry = caps.codec_info[codec.index];
      entry.valid = 1;
      entry.max_width = codec.width;
      entry.max_height = codec.height;
      entry.max_pixels_per_frame = codec.width * codec.height;
      entry.max_level = codec.level;
    }
    copyOut(out, caps);
    return 0;
  }

  default:
    // The VBIOS and the rest: nothing the driver can answer yet.
    return -EINVAL;
  }
}
} // namespace desktop::amdgpu
