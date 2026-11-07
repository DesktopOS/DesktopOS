/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU device description
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "firmware.h"
#include "protocol.h"
#include "registers.h"
#include "ring.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// The shader layout a gpu_info firmware file describes (amdgpu_ucode.h's gpu_info_firmware_v1_0),
// which amdgpu_device_parse_gpu_info_fw reads on the Raven family in place of an IP discovery
// table.
struct ShaderLayout {
  uint32_t shaderEngines = 0;
  uint32_t cusPerShaderArray = 0;
  uint32_t shaderArraysPerEngine = 0;
  uint32_t backendsPerEngine = 0;
  uint32_t textureChannelCaches = 0;
  uint32_t gprs = 0;
  uint32_t maxGsThreads = 0;
  uint32_t gsTableDepth = 0;
  uint32_t gsPrimBufferDepth = 0;
  uint32_t parameterCacheDepth = 0;
  uint32_t doubleOffchipLdsBuffer = 0;
  uint32_t waveSize = 0;

  // Empty if the file is not a version 1 gpu_info file or its table is short.
  static std::optional<ShaderLayout> parse(const Firmware &file);
};

// A firmware image's version and feature version, as AMDGPU_INFO_FW_VERSION reports it.
struct FirmwareVersion {
  uint32_t version = 0;
  uint32_t feature = 0;
};

// What the driver learned about the device while bringing it up, from which it describes the
// device as amdgpu would: the capset virglrenderer builds from libdrm's queries, and the answers to
// the amdgpu_info queries a client makes through QUERY_INFO. Each field comes from where amdgpu
// takes it where the driver can reach that; README.md lists the exceptions.
struct DeviceFacts {
  uint16_t device = 0;
  uint8_t pciRevision = 0;
  // soc15_get_rev_id's strap revision, and the external revision soc15_common_early_init derives.
  uint32_t chipRevision = 0;
  uint32_t externalRevision = 0;
  ShaderLayout layout;
  // gfx_v9_0_get_cu_info and gfx_v9_0_init_always_on_cu_mask, by shader engine and array.
  uint32_t cuBitmap[4][4] = {};
  uint32_t alwaysOnBitmap[4][4] = {};
  uint32_t activeCus = 0;
  uint32_t alwaysOnMask = 0;
  // gfx_v9_0_setup_rb.
  uint32_t enabledBackends = 0;
  uint32_t gbAddrConfig = 0;
  // The SMU's graphics clock range, in kHz.
  uint32_t minEngineClock = 0;
  uint32_t maxEngineClock = 0;
  // The PCI Express generation and lane count the function supports.
  uint32_t pcieGen = 0;
  uint32_t pcieLanes = 0;
  // By AMDGPU_INFO_FW_* type, with index 0; `mec2` answers AMDGPU_INFO_FW_GFX_MEC with index 1.
  std::map<uint32_t, FirmwareVersion> firmware;
  FirmwareVersion mec2;
  // The carve-out's size, which amdgpu reports as the VRAM heap's total.
  uint64_t vramTotal = 0;
  // Whether the video engine passed its check and serves clients, whose firmware version is then
  // AMDGPU_INFO_FW_VCN's; and whether its encoder did too, without which the engine decodes alone.
  bool video = false;
  bool videoEncode = false;
  std::string marketingName;
};

// What one client may allocate and has allocated, which the memory queries report in place of
// amdgpu's device-wide numbers: the client can use only its own quota.
struct MemoryReport {
  uint64_t vramLimit = 0;
  uint64_t vramUsed = 0;
  uint64_t gttLimit = 0;
  uint64_t gttUsed = 0;
};

// The last GPUVM fault in a client's address space, as AMDGPU_INFO_GPUVM_FAULT reports it. `hub`
// is amdgpu's number for the hub: AMDGPU_GFXHUB(0) or AMDGPU_MMHUB0(0).
struct FaultReport {
  uint64_t address = 0;
  uint32_t status = 0;
  uint32_t hub = 0;
};
inline constexpr uint32_t kGfxhubNumber = 0;
inline constexpr uint32_t kMmhubNumber = 8;

// The rings the driver offers each client, as virtio timelines: amdgpu_virtio numbers them from 1
// in the order of amdgpu's IP types, one for each available ring, so the video engine's decode ring
// and two encode rings follow the graphics ring and the compute queue. Without the video engine
// its rings are not available and their timelines go unused. After them comes the timeline a
// context's presentations complete on, which no ring runs.
inline constexpr uint32_t kGraphicsTimeline = 1;
inline constexpr uint32_t kComputeTimeline = 2;
inline constexpr uint32_t kVideoDecodeTimeline = 3;
inline constexpr uint32_t kVideoEncodeTimeline = 4;
inline constexpr uint32_t kVideoEncodeRings = 2;
inline constexpr uint32_t kPresentTimeline = kVideoEncodeTimeline + kVideoEncodeRings;
inline constexpr uint32_t kTimelines = kPresentTimeline + 1;

// amdgpu's client address space on GMC 9 as it sets it up on Raven: a 48-bit space whose upper
// half is reached through the sign-extended high range, less AMDGPU_VA_RESERVED_BOTTOM below and
// AMDGPU_VA_RESERVED_TOP above (amdgpu_vm.h, amdgpu_gmc.h).
inline constexpr uint64_t kVaReservedBottom = 1ull << 16;
inline constexpr uint64_t kVaReservedTop = (1ull << 22) + (1ull << 16);
inline constexpr uint64_t kVaSize = 1ull << 48;
inline constexpr uint64_t kVaHoleStart = 0x0000800000000000ull;
inline constexpr uint64_t kVaHoleEnd = 0xffff800000000000ull;

class DeviceInfo {
public:
  DeviceInfo(const Mmio &mmio, DeviceFacts facts) : mmio_(mmio), facts_(std::move(facts)) {}

  const DeviceFacts &facts() const { return facts_; }

  // virgl_renderer_capset_drm for the AMDGPU context type, as amdgpu_renderer_probe fills it.
  std::vector<uint8_t> capset() const;

  // Answers `request` as amdgpu_info_ioctl would, writing up to request.return_size bytes to `out`,
  // which is that long and zeroed. Returns zero or a negative errno, as the ioctl does.
  int32_t answer(const drm_amdgpu_info &request, std::span<uint8_t> out, const MemoryReport &memory,
                 const FaultReport &fault) const;

  // libdrm's amdgpu_heap_info for the VRAM, CPU-visible VRAM and GTT heaps, which the response
  // memory also carries.
  void heaps(const MemoryReport &memory, amdgpu_heap_info &vram, amdgpu_heap_info &visible,
             amdgpu_heap_info &gtt) const;

private:
  drm_amdgpu_info_device deviceInfo() const;
  int32_t hardwareIp(uint32_t type, drm_amdgpu_info_hw_ip &ip) const;
  uint64_t clock() const;

  const Mmio &mmio_;
  DeviceFacts facts_;
};

// Reads the shader array and render backend harvest registers into `facts`, as gfx_v9_0 does once
// the golden settings are in, using the layout `facts` already holds.
void readShaderHarvest(const Mmio &mmio, DeviceFacts &facts);

// The product name libdrm's amdgpu.ids gives the device and revision, or an empty string.
std::string marketingName(const std::string &table, uint16_t device, uint8_t revision);

// Where the build installs libdrm's amdgpu.ids.
inline constexpr const char *kMarketingNames = "/Desktop/Data/libdrm/amdgpu.ids";
} // namespace desktop::amdgpu
