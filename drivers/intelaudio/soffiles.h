/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound Open Firmware images and topologies
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The files Intel's audio DSP runs from under Sound Open Firmware's IPC4: the firmware image and
// its libraries (.ri), read as Linux's ipc4-loader.c reads their extended manifest, and the
// topologies (.tplg) that describe the pipelines to build on it, in ALSA's topology format. Each
// parser checks its file's structure and returns null, or why it refused the file. See
// drivers/intelaudio/README.md#the-dsp.
namespace desktop::intelaudio::sof {

using Uuid = std::array<uint8_t, 16>;

// One of a module's measured configurations: the buffer sizes it was measured with, and the
// cycles it took a period.
struct ModuleConfig {
  uint32_t ibs = 0, obs = 0, cpc = 0;
};

// A module the image carries, by the ID the DSP knows it by: its index in the image, with the
// library's number above bit 12; its type, whose bits say the domain it runs in and the
// configuration it is initialized with; and how many instances of it the firmware allows.
struct Module {
  uint32_t id = 0, type = 0;
  std::string name;
  Uuid uuid{};
  uint16_t instances = 0;
  std::vector<ModuleConfig> configs;
};

// A firmware image or library: the part of the file the DSP is sent, and what its manifest says.
struct Image {
  std::span<const uint8_t> payload;
  std::string name;
  uint16_t major = 0, minor = 0, hotfix = 0, build = 0;
  std::vector<Module> modules;

  const Module *module(const Uuid &uuid) const;
};
// `library` is 0 for the base firmware, and the number the library is loaded as otherwise. The
// image's payload refers into the file.
const char *parseImage(std::span<const uint8_t> file, unsigned library, Image &image);

// A topology's vendor tuples: a token from Linux's include/uapi/sound/sof/tokens.h and its value.
struct Tuple {
  uint32_t token = 0, value = 0;
  std::string string;
  Uuid uuid{};
};

// One audio format a widget's pin takes, from the SOF_TKN_CAVS_AUDIO_FORMAT tokens, with the
// buffer size the pin needs for a millisecond of it.
struct AudioFormat {
  uint32_t rate = 0, depth = 0, validDepth = 0, channels = 0, channelMap = 0, channelConfig = 0;
  uint32_t interleaving = 0, formatConfig = 0, sampleType = 0, bufferSize = 0;
};

// A widget's control: a mixer's range, or the data a bytes control holds (after its ABI header,
// with the parameter ID the header gives).
struct Control {
  enum Kind { kMixer, kEnum, kBytes };
  std::string name;
  Kind kind = kMixer;
  uint32_t minimum = 0, maximum = 0, channels = 0, parameter = 0;
  std::vector<uint8_t> data;
};

// A widget of the topology's graph: its name, the DAPM type, the pipeline its block belongs to,
// its tuples, and the formats of its input and output pins as its tuples give them.
struct Widget {
  std::string name, stream;
  uint32_t type = 0, pipeline = 0;
  std::vector<Tuple> tuples;
  std::vector<AudioFormat> inputs, outputs;
  std::vector<Control> controls;

  // The first value of `token`, or `fallback`.
  uint32_t word(uint32_t token, uint32_t fallback = 0) const;
  const Tuple *find(uint32_t token) const;
};

struct Route {
  std::string source, sink, control;
  uint32_t pipeline = 0;
};

// A back-end link's configuration: its name, its ID, and its tuples.
struct Link {
  std::string name;
  uint32_t id = 0;
  std::vector<Tuple> tuples;
};

struct Topology {
  std::vector<Widget> widgets;
  std::vector<Route> routes;
  std::vector<Link> links;

  const Widget *widget(std::string_view name) const;
};
// The DAPM widget types the drivers build pipelines from, as include/uapi/sound/asoc.h numbers
// them.
enum WidgetType : uint32_t {
  kMixerWidget = 3,
  kGainWidget = 4,
  kHostInput = 11,
  kHostOutput = 12,
  kDaiInput = 13,
  kDaiOutput = 14,
  kBufferWidget = 16,
  kScheduler = 17,
  kEffect = 18,
};
const char *parseTopology(std::span<const uint8_t> file, Topology &topology);

} // namespace desktop::intelaudio::sof
