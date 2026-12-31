/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot splash
 *   Desktop Boot Loader
 **********************************************************/
#pragma once
#include "efi.h"
#include <desktop/framebuffer.h>

namespace desktop::efi {

// Fills the screen with the boot splash: artwork/scene.svg scaled to cover it, with the logo
// centered where the scene places it. The kernel draws nothing over it unless the keepconsole boot
// option is set, so it stays until the compositor's first frame. See artwork/README.md.
//
// Paints the desktop color instead if there is not enough memory to scale the pictures, so the
// screen never keeps what the firmware left on it.
void drawSplash(BootServices &boot, uint64_t framebuffer, const FramebufferLayout &layout);
} // namespace desktop::efi
