/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound Open Firmware pipelines for a path through the DSP
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <map>
#include <span>
#include <string_view>
#include <vector>

#include "soffiles.h"

// The IPC4 messages that build a path through Intel's audio DSP from a topology, playing from a
// host's stream to a link or recording from a link to a host's stream: the pipelines its widgets
// belong to, a module instance for each widget with its controls, the bindings between them, and
// the state changes that start, stop and take them down. They are laid out as Linux's
// sound/soc/sof/ipc4-topology.c, ipc4-control.c and ipc4-pcm.c lay them out. See
// drivers/intelaudio/README.md#the-dsp.
namespace desktop::intelaudio::sof {

// One IPC4 message: its primary and extension words, and its payload. A module's large
// configuration parameter (a module message of type 4) is in its one-chunk form; one larger
// than the DSP's mailbox goes in chunks (Dsp::setLargeConfig).
struct Message {
  uint32_t primary = 0, extension = 0;
  std::vector<uint8_t> payload;
};

// What a path is built for: the samples the host's stream carries, as their rate, channels and
// valid bits of signed integers aligned to the low end of their container; the host stream's tag;
// the tag of the link stream the gateway at the other end uses, and for an ALH gateway the
// SoundWire link and PDI that stream is of; and whether its processing switches, such as a
// compressor's, are on.
struct PathParams {
  uint32_t rate = 48000, channels = 2, validDepth = 16;
  uint8_t hostTag = 1, linkTag = 1;
  unsigned link = 0, pdi = 0;
  bool processing = false;
};

// The numbers taken so far for pipelines and for each module's instances, by the module's ID. Paths
// the DSP may have at once are built with the same one.
struct Numbers {
  uint32_t pipelines = 0;
  std::map<uint32_t, uint32_t> instances;
};

struct Path {
  // Each pipeline created before its first module, each module initialized and its controls
  // set, and then the modules bound in path order.
  std::vector<Message> setup;
  // The link's pipeline, which the DAI copier is in, and the others: each paused and then running,
  // from the end sound leaves the path at, and each paused, from the end it enters at.
  std::vector<Message> startLink, startHost, stopLink, stopHost;
  // The pipelines reset, the bindings between pipelines undone, and the pipelines deleted, which
  // frees their modules.
  std::vector<Message> teardown;
};

// Builds the path sound enters at the copier widget named `from`: a host copier, whose path plays
// to a link, SoundWire's through an ALH gateway or an HD Audio codec's through an HDA one, or an
// ALH DAI copier, whose path records to the host. It follows the topology's routes to
// the copier at the other end, each widget's module found by its UUID in `images`. Returns null, or
// why the path cannot be built.
const char *buildPath(const Topology &topology, std::span<const Image> images,
                      std::string_view from, const PathParams &params, Numbers &numbers,
                      Path &path);

} // namespace desktop::intelaudio::sof
