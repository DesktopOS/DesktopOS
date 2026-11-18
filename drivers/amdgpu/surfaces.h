/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU scan-out layouts
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <algorithm>
#include <cstdint>
#include <drm-uapi/drm_fourcc.h>

// The layouts a pipe scans out besides linear: GFX9's 64K_S_X tiles, and the same tiles carrying
// DCC whose metadata the display reads from a display-shaped copy that RADV retiles from what it
// draws with. What names them and what the pipe's registers hold for them, arithmetic only, so it
// is tested on the build machine against what amdgpu and Mesa used on the laptop
// (surfaces_test.cpp). See The display engine in the README.
namespace desktop::amdgpu {

// The first external revision whose DCC has its constant encoding, Raven 2's: amdgpu's
// add_gfx9_modifiers offers it from there, and Mesa's has_dcc_constant_encode is set for the same
// chips, which it tells apart by the revision this driver reports.
inline constexpr uint32_t kConstantEncodeRevision = 0x81;

// The two layouts for a GPU whose GB_ADDR_CONFIG is `gbAddrConfig`: their DRM format modifiers,
// with the pipe and bank XOR bits amdgpu_dm's add_gfx9_modifiers and Mesa's
// ac_get_supported_modifiers both derive, and the display's ADDR_CONFIG for them, as
// fill_gfx9_tiling_info_from_modifier and hubp1_program_tiling derive that.
struct TiledFormat {
  // 64K_S_X, without compression.
  uint64_t modifier = 0;
  // 64K_S_X with DCC in 64-byte independent blocks and a retiled copy of its metadata for the
  // display: the modifier Hyprland's buffers had on the laptop, whose two render backends leave
  // the display no metadata it can read as the GPU draws it.
  uint64_t compressedModifier = 0;
  uint32_t addrConfig = 0;

  constexpr TiledFormat(uint32_t gbAddrConfig, uint32_t externalRevision) {
    auto field = [gbAddrConfig](unsigned shift, uint32_t mask) {
      return (gbAddrConfig >> shift) & mask;
    };
    auto pipes = field(kAddrNumPipesShift, 7);
    auto banks = field(kAddrNumBanksShift, 7);
    auto engines = field(kAddrNumShaderEnginesShift, 3);
    auto backendsPerEngine = field(kAddrNumRbPerSeShift, 3);
    auto pipeXorBits = std::min(pipes + engines, 8u);
    auto bankXorBits = std::min(banks, 8u - pipeXorBits);
    modifier = AMD_FMT_MOD | AMD_FMT_MOD_SET(TILE, AMD_FMT_MOD_TILE_GFX9_64K_S_X) |
               AMD_FMT_MOD_SET(TILE_VERSION, AMD_FMT_MOD_TILE_VER_GFX9) |
               AMD_FMT_MOD_SET(PIPE_XOR_BITS, pipeXorBits) |
               AMD_FMT_MOD_SET(BANK_XOR_BITS, bankXorBits);
    uint64_t constantEncode = externalRevision >= kConstantEncodeRevision;
    compressedModifier = modifier | AMD_FMT_MOD_SET(DCC, 1) | AMD_FMT_MOD_SET(DCC_RETILE, 1) |
                         AMD_FMT_MOD_SET(DCC_INDEPENDENT_64B, 1) |
                         AMD_FMT_MOD_SET(DCC_MAX_COMPRESSED_BLOCK, AMD_FMT_MOD_DCC_BLOCK_64B) |
                         AMD_FMT_MOD_SET(DCC_CONSTANT_ENCODE, constantEncode) |
                         AMD_FMT_MOD_SET(RB, uint64_t{backendsPerEngine + engines}) |
                         AMD_FMT_MOD_SET(PIPE, uint64_t{pipes});

    // The pipes and shader engines the XOR bits imply, the banks, and the rest from the GPU. The
    // pipe interleave is GB_ADDR_CONFIG's field as it is: hubp1_program_tiling writes the size in
    // bytes into the two-bit field, which keeps only the zero a 256-byte interleave gives.
    auto pipesLog2 = std::min(5u, pipeXorBits);
    addrConfig = pipesLog2 | (bankXorBits << 3) | (field(kAddrPipeInterleaveShift, 3) << 6) |
                 ((pipeXorBits - pipesLog2) << 8) | (backendsPerEngine << 10) |
                 (field(kAddrMaxCompressedFragsShift, 3) << 12);
  }

  // 64 KB blocks of 128x128 pixels at 32 bits: a surface is whole blocks, and starts on one.
  static constexpr uint32_t kBlockPixels = 128;
  static constexpr uint64_t kBlockBytes = 64 * 1024;

  // The metadata the display reads is aligned to neither pipes nor render backends, which makes
  // addrlib's metadata blocks 4 KB, a byte for each 256-byte block of pixels, and at 32 bits each
  // covers 512x512 pixels (Gfx9Lib::HwlComputeDccInfo). Its pitch is the surface's width in whole
  // blocks, as Mesa gives it in pixels for the modifier's second plane (display_dcc_pitch_max + 1),
  // and it covers the surface's height in whole blocks too.
  static constexpr uint32_t kMetaBlockPixels = 512;
  static constexpr uint64_t kMetaBlockBytes = 4096;

  static constexpr uint32_t metaPitch(uint32_t width) {
    return (width + kMetaBlockPixels - 1) / kMetaBlockPixels * kMetaBlockPixels;
  }

  static constexpr uint64_t metaBytes(uint32_t metaPitch, uint32_t height) {
    auto rows = (uint64_t{height} + kMetaBlockPixels - 1) / kMetaBlockPixels;
    return uint64_t{metaPitch} / kMetaBlockPixels * rows * kMetaBlockBytes;
  }
};

// DCSURF_SURFACE_PITCH for a surface `pitch` pixels to a row, with metadata `metaPitch` pixels to
// a row where it has some: each less one, as hubp1_program_size writes them.
constexpr uint32_t surfacePitch(uint32_t pitch, uint32_t metaPitch) {
  auto value = (pitch - 1) & kSurfacePitchMask;
  if (metaPitch) {
    value |= ((metaPitch - 1) << kMetaPitchShift) & kMetaPitchMask;
  }
  return value;
}
} // namespace desktop::amdgpu
