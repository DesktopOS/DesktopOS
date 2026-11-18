/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU scan-out layout tests
 *   Desktop Drivers
 **********************************************************/
#include "surfaces.h"

#include <cstdio>

using namespace desktop::amdgpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// The laptop's GB_ADDR_CONFIG, as Linux's RADV reported it, and Picasso's external revision.
constexpr uint32_t kLaptopAddrConfig = 0x24000042;
constexpr uint32_t kPicassoRevision = 0x41;
} // namespace

int main() {
  const TiledFormat laptop(kLaptopAddrConfig, kPicassoRevision);

  // The DRM state under Hyprland: both displays' framebuffers had this modifier.
  check("the compressed layout is Hyprland's", laptop.compressedModifier == 0x0200000440417901);
  // The same without DCC: 64K_S_X, pipe XOR bits 2, bank XOR bits 0.
  check("the tiled layout is Hyprland's without its DCC", laptop.modifier == 0x0200000000401901);
  check("Picasso's compressed layout does not encode constants",
        !AMD_FMT_MOD_GET(DCC_CONSTANT_ENCODE, laptop.compressedModifier));
  check(
      "Raven 2's compressed layout encodes constants",
      AMD_FMT_MOD_GET(DCC_CONSTANT_ENCODE,
                      TiledFormat(kLaptopAddrConfig, kConstantEncodeRevision).compressedModifier));

  // amdgpu wrote this ADDR_CONFIG for Hyprland's buffers in the trace.
  check("the display's address configuration matches the trace", laptop.addrConfig == 0x1402);

  // The DRM state gave the second plane, the metadata the display reads, a pitch of 2048 pixels for
  // the panel's 1920-pixel rows and 2560 for the monitor's, and 64 KB before the third plane.
  check("the panel's metadata pitch", TiledFormat::metaPitch(1920) == 2048);
  check("the monitor's metadata pitch", TiledFormat::metaPitch(2560) == 2560);
  check("the panel's metadata fits before the next plane",
        TiledFormat::metaBytes(2048, 1080) <= 65536);
  check("the monitor's metadata fits before the next plane",
        TiledFormat::metaBytes(2560, 1440) <= 65536);
  check("a whole block of metadata covers 512x512 pixels",
        TiledFormat::metaBytes(512, 512) == 4096);

  // What amdgpu wrote for the panel's compressed surface in the hotplug trace, and its pitch
  // without metadata, as for 1920-pixel tiled rows.
  check("the compressed pitch matches the trace", surfacePitch(1920, 2048) == 0x07ff077f);
  check("a pitch without metadata leaves its field clear", surfacePitch(1920, 0) == 0x0000077f);
  check("the surface control enables DCC as the trace did", kSurfaceDcc == 0x00000606);
  return failures ? 1 : 0;
}
