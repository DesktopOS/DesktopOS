/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound Open Firmware pipelines for a path through the DSP
 *   Desktop Drivers
 **********************************************************/
#include "pipelines.h"

#include <algorithm>

namespace desktop::intelaudio::sof {
namespace {
// Message types, in bits 28:24 of the primary word: module messages, with bit 30 set, and global
// ones (include/sound/sof/ipc4/header.h).
constexpr uint32_t kModuleTarget = 1u << 30;
constexpr uint32_t kInitInstance = 0, kSetLargeConfig = 4, kBind = 5, kUnbind = 6;
constexpr uint32_t kCreatePipeline = 17, kDeletePipeline = 18, kSetPipelineState = 19;
constexpr uint32_t kReset = 2, kPaused = 3, kRunning = 4;
constexpr uint32_t kFirstBlock = 1u << 29, kLastBlock = 1u << 28, kPayloadPresent = 1u << 29;
constexpr uint32_t kMultiplePipelines = 1;
// CREATE_PIPELINE's payload: its length in words, with an array of objects, the one object's
// header (the last, memory data, three words), then the domain, stack and heap.
constexpr uint32_t kPipelinePayloadHeader = 7 | 1u << 24, kMemoryObject = 1 | 1u << 1 | 3u << 16;

// The topology's tokens (include/uapi/sound/sof/tokens.h).
constexpr uint32_t kDaiType = 154;
constexpr uint32_t kPriority = 201, kSchedulerCore = 203, kLowPowerMode = 207;
constexpr uint32_t kRampType = 260, kRampDuration = 261, kGainValue = 262;
constexpr uint32_t kCore = 404, kUuid = 405, kIsPages = 409;
constexpr uint32_t kInputPins = 411, kOutputPins = 412, kStackBytes = 420, kHeapBytes = 421;
constexpr uint32_t kNodeType = 1980, kDeepBufferMs = 1981;

// Module parameters: a gain's volume, and the generic switch, enum and bytes controls.
constexpr uint32_t kGainParameter = 0, kSwitchParameter = 200, kEnumParameter = 201;
constexpr uint32_t kBytesParameter = 202;
constexpr uint32_t kAllChannels = 0xffffffff, kUnityGain = 0x7fffffff;
// A module's manifest type: run in the low-latency domain, in the data-processing domain, and
// initialized with the base configuration alone (0) or with its extension (1).
constexpr uint32_t kLowLatency = 1u << 5, kDataProcessing = 1u << 6;
constexpr uint32_t initConfig(uint32_t type) { return (type >> 8) & 0xf; }
constexpr uint32_t kExtended = 1;
// The copier's gateways: none, for a copier between modules, and the HDA DMA configuration an ALH
// gateway is given.
constexpr uint32_t kNoGateway = 0xffffffff, kDmaConfig = 0x1000;
constexpr uint8_t kHdaDma = 1;
constexpr size_t kDmaMappings = 16;

// What a module instance takes in the firmware's memory, as ipc4-topology.h counts it.
constexpr uint32_t kPipelineObject = 448, kListItem = 12, kLowLatencyTask = 72, kQueueObject = 128;
constexpr uint32_t kQueues = 8;
constexpr uint32_t roundUp64(uint32_t value) { return (value + 63) & ~63u; }

struct Writer {
  std::vector<uint8_t> bytes;
  void word(uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<uint8_t>(value >> shift));
  }
  void half(uint16_t value) {
    bytes.push_back(static_cast<uint8_t>(value));
    bytes.push_back(static_cast<uint8_t>(value >> 8));
  }
  void format(const AudioFormat &format) {
    word(format.rate);
    word(format.depth);
    word(format.channelMap);
    word(format.channelConfig);
    word(format.interleaving);
    word(format.formatConfig);
  }
};

// What a format's configuration word says of its samples, which formats are matched by.
struct Shape {
  uint32_t rate, channels, validDepth, sampleType;
  bool operator==(const Shape &) const = default;
};
Shape shapeOf(const AudioFormat &format) {
  auto config = format.formatConfig;
  return {format.rate, config & 0xff, (config >> 8) & 0xff, (config >> 16) & 0xff};
}

// As sof_ipc4_init_input_audio_fmt: the one format where every input format is the same, and
// otherwise the first that matches the samples coming in.
const AudioFormat *chooseInput(const std::vector<AudioFormat> &formats, const Shape &incoming) {
  if (formats.empty())
    return nullptr;
  bool same = std::all_of(formats.begin(), formats.end(), [&](const AudioFormat &each) {
    return each.rate == formats[0].rate && each.depth == formats[0].depth &&
           each.formatConfig == formats[0].formatConfig;
  });
  if (same)
    return &formats[0];
  for (auto &each : formats)
    if (shapeOf(each) == incoming)
      return &each;
  return nullptr;
}

// The one output format, or the first that matches the input's samples, or else the first.
const AudioFormat *chooseOutput(const std::vector<AudioFormat> &formats, const AudioFormat &input) {
  if (formats.empty())
    return nullptr;
  for (auto &each : formats)
    if (shapeOf(each) == shapeOf(input))
      return &each;
  return &formats[0];
}

// The first format of exactly these samples.
const AudioFormat *findFormat(const std::vector<AudioFormat> &formats, const Shape &shape) {
  for (auto &each : formats)
    if (shapeOf(each) == shape)
      return &each;
  return nullptr;
}

// The highest cycles a period the manifest measured the module at with these buffer sizes, or 0
// where it has none, as sof_ipc4_update_cpc_from_manifest picks it.
uint32_t cyclesOf(const Module &module, uint32_t ibs, uint32_t obs) {
  uint32_t cpc = 0;
  for (auto &config : module.configs)
    if (config.ibs == ibs && config.obs == obs)
      cpc = std::max(cpc, config.cpc);
  return cpc;
}

const Module *findModule(std::span<const Image> images, const Uuid &uuid) {
  for (auto &image : images)
    if (auto *module = image.module(uuid))
      return module;
  return nullptr;
}

uint32_t moduleMessage(uint32_t type, uint32_t module, uint32_t instance) {
  return kModuleTarget | type << 24 | instance << 16 | module;
}
uint32_t globalMessage(uint32_t type, uint32_t instance, uint32_t low) {
  return type << 24 | instance << 16 | low;
}

struct Pipeline {
  const Widget *scheduler = nullptr;
  uint32_t id = 0, instance = 0, pages = 0, heap = 0, stack = 0;
  bool created = false;
};

struct Instance {
  const Widget *widget = nullptr;
  const Module *module = nullptr;
  uint32_t instance = 0;
  size_t pipeline = 0;
  const AudioFormat *input = nullptr, *output = nullptr;
};

Message configuration(const Instance &each, uint32_t parameter, std::vector<uint8_t> data) {
  Message message;
  message.primary = moduleMessage(kSetLargeConfig, each.module->id, each.instance);
  message.extension = kFirstBlock | kLastBlock | (parameter & 0xff) << 20 |
                      static_cast<uint32_t>(data.size() & 0xfffff);
  message.payload = std::move(data);
  return message;
}

// A mixer or enum control's value for every channel, as sof_ipc4_set_generic_control_data sends
// it: the control's index among the widget's controls of its kind, the channels, and a value for
// each.
std::vector<uint8_t> channelValues(uint32_t index, uint32_t channels, uint32_t value) {
  Writer writer;
  writer.half(static_cast<uint16_t>(index));
  writer.half(static_cast<uint16_t>(channels));
  for (int reserved = 0; reserved < 4; ++reserved)
    writer.word(0);
  for (uint32_t channel = 0; channel < channels; ++channel) {
    writer.word(channel);
    writer.word(value);
  }
  return std::move(writer.bytes);
}

// The messages that set a widget's controls once its module is initialized, last control first, as
// Linux's list of them is in reverse: volumes at 0 dB, the processing switches as `processing` has
// them, enums at their first item, and the bytes the topology gives.
const char *setControls(const Instance &each, bool processing, std::vector<Message> &messages) {
  auto &controls = each.widget->controls;
  for (size_t at = controls.size(); at-- > 0;) {
    auto &control = controls[at];
    uint32_t index = 0;
    for (size_t earlier = 0; earlier < at; ++earlier)
      index += controls[earlier].kind == control.kind;
    switch (control.kind) {
    case Control::kMixer:
      if (control.maximum == 1) {
        messages.push_back(configuration(
            each, kSwitchParameter, channelValues(index, control.channels, processing ? 1 : 0)));
      } else {
        Writer writer;
        writer.word(kAllChannels);
        writer.word(kUnityGain);
        writer.word(each.widget->word(kRampType));
        writer.word(0);
        writer.word(each.widget->word(kRampDuration));
        writer.word(0);
        messages.push_back(configuration(each, kGainParameter, std::move(writer.bytes)));
      }
      break;
    case Control::kEnum:
      messages.push_back(
          configuration(each, kEnumParameter, channelValues(index, control.channels, 0)));
      break;
    case Control::kBytes:
      if (control.data.empty())
        break;
      if (control.parameter == kBytesParameter) {
        Writer writer;
        writer.half(static_cast<uint16_t>(index));
        writer.half(static_cast<uint16_t>(control.data.size()));
        for (int reserved = 0; reserved < 4; ++reserved)
          writer.word(0);
        writer.bytes.insert(writer.bytes.end(), control.data.begin(), control.data.end());
        messages.push_back(configuration(each, kBytesParameter, std::move(writer.bytes)));
      } else {
        if (control.parameter > 0xff)
          return "a bytes control's parameter is out of range";
        messages.push_back(configuration(each, control.parameter, control.data));
      }
      break;
    }
  }
  return nullptr;
}
} // namespace

const char *buildPath(const Topology &topology, std::span<const Image> images,
                      std::string_view from, const PathParams &params, Numbers &numbers,
                      Path &path) {
  path = {};
  // The widgets, from the copier sound enters at along the routes to the one it leaves at, each
  // with one sink.
  std::vector<const Widget *> widgets;
  auto *widget = topology.widget(from);
  if (!widget || (widget->type != kHostInput && widget->type != kDaiOutput))
    return "the topology has no such copier";
  const bool plays = widget->type == kHostInput;
  while (true) {
    widgets.push_back(widget);
    if (widget->type == (plays ? kDaiInput : kHostOutput))
      break;
    if (widgets.size() > topology.widgets.size())
      return "the path loops";
    const Route *next = nullptr;
    for (auto &route : topology.routes) {
      if (route.source != widget->name)
        continue;
      if (next)
        return "the path branches";
      next = &route;
    }
    if (!next)
      return "the path ends before the other end's copier";
    widget = topology.widget(next->sink);
    if (!widget)
      return "a route leads to a widget the topology does not have";
  }

  // Each widget's module, its instance, its pipeline and its formats, pipelines and each module's
  // instances numbered in the order the path meets them.
  auto taken = numbers;
  std::vector<Pipeline> pipelines;
  std::vector<Instance> instances;
  const Shape host{params.rate, params.channels, params.validDepth, 1};
  Shape incoming = host;
  for (auto *each : widgets) {
    Instance instance{each};
    auto *uuid = each->find(kUuid);
    if (!uuid)
      return "a widget has no module UUID";
    instance.module = findModule(images, uuid->uuid);
    if (!instance.module)
      return "a widget's module is in neither the firmware nor its libraries";
    auto type = instance.module->type;
    if ((type & kDataProcessing) || !(type & kLowLatency))
      return "a widget's module does not run in the low-latency domain";
    // The extension lists the formats of a module's pins, which this builds for one of each.
    if (initConfig(type) > kExtended ||
        (initConfig(type) == kExtended &&
         (each->word(kInputPins) != 1 || each->word(kOutputPins) != 1)))
      return "a widget's module needs a configuration this does not build";
    instance.instance = taken.instances[instance.module->id]++;
    if (instance.module->instances && instance.instance >= instance.module->instances)
      return "a module has no instance left";
    auto pipeline = std::find_if(pipelines.begin(), pipelines.end(),
                                 [&](const Pipeline &known) { return known.id == each->pipeline; });
    if (pipeline == pipelines.end()) {
      Pipeline created{nullptr, each->pipeline, taken.pipelines++};
      for (auto &candidate : topology.widgets)
        if (candidate.type == kScheduler && candidate.pipeline == each->pipeline)
          created.scheduler = &candidate;
      if (!created.scheduler)
        return "a widget's pipeline has no scheduler";
      pipelines.push_back(created);
      pipeline = pipelines.end() - 1;
    }
    instance.pipeline = static_cast<size_t>(pipeline - pipelines.begin());
    instance.input = chooseInput(each->inputs, incoming);
    if (!instance.input)
      return "a widget takes no format the samples coming to it match";
    instance.output = each->type == kHostOutput ? findFormat(each->outputs, host)
                                                : chooseOutput(each->outputs, *instance.input);
    if (!instance.output)
      return "a widget gives no format the path can use";
    incoming = shapeOf(*instance.output);
    // As sof_ipc4_update_resource_usage: the pages its task and queues take, its heap added to
    // the pipeline's and its stack the pipeline's if larger.
    auto ibs = instance.input->bufferSize;
    auto task = kPipelineObject + kListItem + each->word(kIsPages) + roundUp64(kLowLatencyTask) +
                kQueues * kListItem + kListItem;
    auto queues = kQueues * (kQueueObject + roundUp64(ibs));
    pipeline->pages += (task + queues + 4095) / 4096;
    pipeline->heap += each->word(kHeapBytes);
    pipeline->stack = std::max(pipeline->stack, each->word(kStackBytes));
    instances.push_back(instance);
  }

  for (auto &each : instances) {
    auto &pipeline = pipelines[each.pipeline];
    if (!pipeline.created) {
      auto *scheduler = pipeline.scheduler;
      if (pipeline.pages > 0x7ff)
        return "a pipeline needs more pages than its message can ask for";
      Message create;
      create.primary = globalMessage(kCreatePipeline, pipeline.instance,
                                     (scheduler->word(kPriority) & 0x1f) << 11 | pipeline.pages);
      create.extension = (scheduler->word(kLowPowerMode) & 1) |
                         (scheduler->word(kSchedulerCore) & 0xf) << 20 | kPayloadPresent;
      Writer writer;
      for (uint32_t word :
           {kPipelinePayloadHeader, 0u, 0u, kMemoryObject, 0u, pipeline.stack, pipeline.heap})
        writer.word(word);
      create.payload = std::move(writer.bytes);
      path.setup.push_back(std::move(create));
      pipeline.created = true;
    }

    // The base configuration every module starts with: its cycles a period, its buffer sizes, its
    // pages, and the format it takes.
    auto *widget = each.widget;
    auto ibs = each.input->bufferSize, obs = each.output->bufferSize;
    Writer writer;
    writer.word(cyclesOf(*each.module, ibs, obs));
    writer.word(ibs);
    writer.word(obs);
    writer.word(widget->word(kIsPages));
    writer.format(*each.input);
    switch (widget->type) {
    case kHostInput:
    case kHostOutput:
    case kBufferWidget:
    case kDaiInput:
    case kDaiOutput: {
      // A copier: its output format, no features, and its gateway: the host's DMA by its tag, the
      // link's, or none; the gateway's buffer, four milliseconds of the samples on its side of
      // a copier that plays and of what a copier that records gives; and the gateway's
      // configuration.
      writer.format(*each.output);
      writer.word(0);
      if (widget->type == kBufferWidget) {
        writer.word(kNoGateway);
        writer.word(0);
        writer.word(1);
        writer.word(0);
        break;
      }
      auto nodeType = widget->word(kNodeType);
      auto buffered = plays ? ibs : obs;
      if (widget->type == kHostInput || widget->type == kHostOutput) {
        auto milliseconds = std::max<uint32_t>(4, widget->word(kDeepBufferMs));
        writer.word(nodeType << 8 | (params.hostTag - 1u));
        writer.word(milliseconds * buffered);
        writer.word(1);
        writer.word(0);
        break;
      }
      auto *daiType = widget->find(kDaiType);
      if (daiType && daiType->string == "HDA" && plays) {
        // The link's DMA by its stream's tag, and the gateway's attributes, one word of none.
        writer.word(nodeType << 8 | (params.linkTag - 1u));
        writer.word(4 * buffered);
        writer.word(1);
        writer.word(0);
        break;
      }
      if (!daiType || daiType->string != "ALH")
        return "the path's DAI copier is not a gateway this driver uses";
      // As intel_ace2x.c numbers the PDI's ALH stream, and hda-dai.c the device it maps to.
      auto alh = params.link * 16 + params.pdi + 3 + (params.pdi >= 2 ? 2 : 0);
      auto device = params.link << 8 | params.pdi;
      auto channels = (plays ? each.output : each.input)->formatConfig & 0xff;
      if (!channels || channels > 8)
        return "the ALH copier's channels are out of range";
      auto mask = (1u << channels) - 1;
      writer.word((nodeType & 0xff) << 8 | (alh & 0xff));
      writer.word(4 * buffered);
      // The ALH blob, four words, and the DMA configuration, 39: 43 words.
      writer.word(43);
      writer.word(0);
      writer.word(1);
      writer.word(device);
      writer.word(mask);
      writer.word(kDmaConfig);
      writer.word(148);
      writer.bytes.push_back(kHdaDma);
      writer.bytes.push_back(1);
      writer.half(0);
      writer.word(params.linkTag - 1u);
      writer.word(params.linkTag);
      writer.word(1);
      writer.word(device);
      writer.word(mask);
      for (size_t mapping = 1; mapping < kDmaMappings; ++mapping) {
        writer.word(0);
        writer.word(0);
      }
      writer.word(0);
      break;
    }
    case kGainWidget:
      writer.word(kAllChannels);
      writer.word(widget->word(kGainValue, kUnityGain));
      writer.word(widget->word(kRampType));
      writer.word(0);
      writer.word(widget->word(kRampDuration));
      writer.word(0);
      break;
    case kMixerWidget:
    case kEffect:
      if (initConfig(each.module->type) == kExtended) {
        // One input pin and one output pin, twelve reserved bytes, and each pin's index, buffer
        // size and format.
        writer.half(1);
        writer.half(1);
        for (int reserved = 0; reserved < 3; ++reserved)
          writer.word(0);
        writer.word(0);
        writer.word(ibs);
        writer.format(*each.input);
        writer.word(0);
        writer.word(obs);
        writer.format(*each.output);
      }
      break;
    default:
      return "the path has a widget of a type sound does not go through";
    }
    Message init;
    init.primary = moduleMessage(kInitInstance, each.module->id, each.instance);
    init.extension = static_cast<uint32_t>(writer.bytes.size() / 4) | pipeline.instance << 16 |
                     (widget->word(kCore) & 0xf) << 24;
    init.payload = std::move(writer.bytes);
    path.setup.push_back(std::move(init));
    if (auto refused = setControls(each, params.processing, path.setup))
      return refused;
  }

  // Each module bound to the next, from its first output to the next one's first input.
  for (size_t at = 1; at < instances.size(); ++at) {
    auto &source = instances[at - 1], &sink = instances[at];
    Message bind;
    bind.primary = moduleMessage(kBind, source.module->id, source.instance);
    bind.extension = sink.module->id | sink.instance << 16;
    path.setup.push_back(std::move(bind));
  }

  auto link = plays ? pipelines.size() - 1 : 0;
  for (size_t at = pipelines.size(); at-- > 0;)
    for (auto state : {kPaused, kRunning})
      (at == link ? path.startLink : path.startHost)
          .push_back({globalMessage(kSetPipelineState, pipelines[at].instance, state)});
  for (size_t at = 0; at < pipelines.size(); ++at)
    (at == link ? path.stopLink : path.stopHost)
        .push_back({globalMessage(kSetPipelineState, pipelines[at].instance, kPaused)});

  if (pipelines.size() == 1) {
    path.teardown.push_back({globalMessage(kSetPipelineState, pipelines[0].instance, kReset)});
  } else {
    Writer writer;
    writer.word(static_cast<uint32_t>(pipelines.size()));
    for (size_t at = pipelines.size(); at-- > 0;)
      writer.word(pipelines[at].instance);
    path.teardown.push_back(
        {globalMessage(kSetPipelineState, 0, kReset), kMultiplePipelines, writer.bytes});
  }
  for (size_t at = 1; at < instances.size(); ++at) {
    auto &source = instances[at - 1], &sink = instances[at];
    if (source.pipeline == sink.pipeline)
      continue;
    path.teardown.push_back({moduleMessage(kUnbind, source.module->id, source.instance),
                             sink.module->id | sink.instance << 16});
  }
  for (auto &pipeline : pipelines)
    path.teardown.push_back({globalMessage(kDeletePipeline, pipeline.instance, 0)});
  numbers = std::move(taken);
  return nullptr;
}

} // namespace desktop::intelaudio::sof
