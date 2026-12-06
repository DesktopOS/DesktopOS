/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound Open Firmware pipelines for a playback path
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "soffiles.h"

// The IPC4 messages that build a playback path on Intel's audio DSP from a topology: the
// pipelines its widgets belong to, a module instance for each widget with its controls, the
// bindings between them, and the state changes that start, stop and take them down. They are laid
// out as Linux's sound/soc/sof/ipc4-topology.c, ipc4-control.c and ipc4-pcm.c lay them out. See
// drivers/intelaudio/README.md#the-dsp.
namespace desktop::intelaudio::sof {

// One IPC4 message: its primary and extension words, and its payload. A module's large
// configuration parameter (a module message of type 4) is in its one-chunk form; one larger
// than the DSP's mailbox goes in chunks (Dsp::setLargeConfig).
struct Message {
  uint32_t primary = 0, extension = 0;
  std::vector<uint8_t> payload;
};

// What a playback path is built for: the samples the host's stream carries, as their rate,
// channels and valid bits of signed integers aligned to the low end of their container; the host
// stream's tag; and, for a path that ends in an ALH gateway, the tag of the link stream the
// gateway sends through and the SoundWire link and PDI that stream goes out on.
struct PlaybackParams {
  uint32_t rate = 48000, channels = 2, validDepth = 16;
  uint8_t hostTag = 1, linkTag = 1;
  unsigned link = 0, pdi = 0;
};

struct Playback {
  // Each pipeline created before its first module, each module initialized and its controls
  // set, and then the modules bound in path order.
  std::vector<Message> setup;
  // Each pipeline paused and then running, from the DAI's end of the path.
  std::vector<Message> start;
  // Each pipeline paused, from the host's end.
  std::vector<Message> stop;
  // The pipelines reset, the bindings between pipelines undone, and the pipelines deleted, which
  // frees their modules.
  std::vector<Message> teardown;
};

// Builds the path that starts at the host copier widget named `host` and follows the topology's
// routes to a DAI widget, each widget's module found by its UUID in `images`. Returns null, or
// why the path cannot be built.
const char *buildPlayback(const Topology &topology, std::span<const Image> images,
                          std::string_view host, const PlaybackParams &params, Playback &playback);

} // namespace desktop::intelaudio::sof
