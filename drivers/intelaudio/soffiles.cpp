/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound Open Firmware images and topologies
 *   Desktop Drivers
 **********************************************************/
#include "soffiles.h"

#include <algorithm>
#include <cstring>

// The images' layouts are those of Linux's include/sound/sof/ext_manifest4.h, read as its
// sound/soc/sof/ipc4-loader.c reads them; both are under the BSD 3-clause license as well as the
// GPL. The topologies' are ALSA's topology format, include/uapi/sound/asoc.h, with Sound Open
// Firmware's vendor tuples.
namespace desktop::intelaudio::sof {
namespace {
uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t *p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

// The extended manifest's header ("$AE1"), which gives its length, after which comes what the
// DSP is sent; the firmware binary header, 0x2000 into that, then the module entries and their
// measured configurations.
constexpr uint32_t kExtendedManifestId = 0x31454124;
constexpr size_t kExtendedHeaderSize = 16, kBinaryHeaderOffset = 0x2000, kBinaryHeaderSize = 52;
constexpr size_t kModuleSize = 116, kModuleConfigSize = 44;
constexpr unsigned kLibraryShift = 12;

std::string name(const uint8_t *bytes, size_t length) {
  auto end = std::find(bytes, bytes + length, 0);
  return std::string(reinterpret_cast<const char *>(bytes), end - bytes);
}

// The topology format: each block's header, then its elements. Names are 44 bytes.
constexpr uint32_t kTopologyMagic = 0x41536f43;
constexpr size_t kBlockHeaderSize = 36, kNameSize = 44;
constexpr uint32_t kMixerBlock = 1, kBytesBlock = 2, kEnumBlock = 3, kGraphBlock = 4;
constexpr uint32_t kWidgetBlock = 5, kBackEndBlock = 10;
constexpr size_t kWidgetSize = 132, kRouteSize = 3 * kNameSize;
// A control's header, with its ops and TLV; then its kind's fields.
constexpr size_t kControlHeaderSize = 204, kControlInfo = 64;
constexpr size_t kMixerSize = kControlHeaderSize + 24 + 8 * 16 + 4;
constexpr size_t kEnumSize = kControlHeaderSize + 8 + 8 * 16 + 12 + 16 * kNameSize * 2 + 4;
constexpr size_t kBytesSize = kControlHeaderSize + 20 + 12 + 4;
constexpr uint32_t kBytesInfo = 5;
// A back-end link's configuration: its streams, then eight hardware configurations of 120 bytes.
constexpr size_t kLinkSize = 1656, kLinkPrivate = 1652;
// Tuple arrays' element types.
constexpr uint32_t kUuidTuple = 0, kStringTuple = 1, kBoolTuple = 2, kByteTuple = 3;
constexpr uint32_t kShortTuple = 5;
// A bytes control's data begins with Sound Open Firmware's ABI header.
constexpr uint32_t kAbiMagic = 0x34464f53;
constexpr size_t kAbiHeaderSize = 32;

// The tokens of a pin's format, in AudioFormat's order, for inputs and for outputs.
constexpr uint32_t kInputFormat = 1900, kOutputFormat = 1930, kFormatTokens = 9;
constexpr uint32_t kInputBuffer = 1970, kOutputBuffer = 1971;
constexpr uint32_t kInputFormats = 415, kOutputFormats = 416;

// Parses one private data area's tuple arrays.
const char *parseTuples(std::span<const uint8_t> data, std::vector<Tuple> &tuples) {
  size_t at = 0;
  while (at < data.size()) {
    if (data.size() - at < 12)
      return "a tuple array's header is cut short";
    auto size = le32(&data[at]), type = le32(&data[at + 4]), count = le32(&data[at + 8]);
    if (size < 12 || size > data.size() - at)
      return "a tuple array's size is out of range";
    size_t element = type == kUuidTuple ? 20 : type == kStringTuple ? 4 + kNameSize : 8;
    if (type > kShortTuple || 12 + size_t{count} * element > size)
      return "a tuple array's elements are out of range";
    for (uint32_t index = 0; index < count; ++index) {
      auto *entry = &data[at + 12 + index * element];
      Tuple tuple;
      tuple.token = le32(entry);
      if (type == kUuidTuple)
        std::memcpy(tuple.uuid.data(), entry + 4, tuple.uuid.size());
      else if (type == kStringTuple)
        tuple.string = name(entry + 4, kNameSize);
      else
        tuple.value = le32(entry + 4);
      if (type == kBoolTuple || type == kShortTuple)
        tuple.value &= 0xffff;
      else if (type == kByteTuple)
        tuple.value &= 0xff;
      tuples.push_back(std::move(tuple));
    }
    at += size;
  }
  return nullptr;
}

// A widget's pin formats, as Linux's sof_update_ipc_object fills them: the nth tuple of each
// token goes to the nth format, up to the number of formats the widget declares.
void parseFormats(const std::vector<Tuple> &tuples, uint32_t first, uint32_t buffer, size_t count,
                  std::vector<AudioFormat> &formats) {
  formats.assign(count, {});
  std::vector<size_t> seen(kFormatTokens + 1);
  for (auto &tuple : tuples) {
    size_t field;
    if (tuple.token >= first && tuple.token < first + kFormatTokens)
      field = tuple.token - first;
    else if (tuple.token == buffer)
      field = kFormatTokens;
    else
      continue;
    auto index = seen[field]++;
    if (index >= count)
      continue;
    auto &format = formats[index];
    uint32_t *fields[] = {&format.rate,         &format.depth,        &format.validDepth,
                          &format.channels,     &format.channelMap,   &format.channelConfig,
                          &format.interleaving, &format.formatConfig, &format.sampleType,
                          &format.bufferSize};
    *fields[field] = tuple.value;
  }
}

// A control and its private data, returning the bytes it takes or 0 if it is out of range.
size_t parseControl(std::span<const uint8_t> data, Control &control, const char *&refused) {
  if (data.size() < kControlHeaderSize) {
    refused = "a control is cut short";
    return 0;
  }
  control.name = name(&data[8], kNameSize);
  auto info = le32(&data[kControlInfo]);
  auto *fields = &data[kControlHeaderSize];
  size_t size, privateSize;
  if (info == kBytesInfo) {
    control.kind = Control::kBytes;
    size = kBytesSize;
    if (data.size() < size)
      return refused = "a bytes control is cut short", 0;
    control.maximum = le32(fields + 4);
    privateSize = le32(fields + 32);
  } else if (info == 4 || info == 6 || (info >= 65 && info <= 67)) {
    control.kind = Control::kEnum;
    size = kEnumSize;
    if (data.size() < size)
      return refused = "an enumerated control is cut short", 0;
    control.channels = le32(fields + 4);
    control.maximum = le32(fields + 8 + 8 * 16);
    privateSize = le32(&data[size - 4]);
  } else {
    control.kind = Control::kMixer;
    size = kMixerSize;
    if (data.size() < size)
      return refused = "a mixer control is cut short", 0;
    control.minimum = le32(fields + 4);
    control.maximum = le32(fields + 8);
    control.channels = le32(fields + 20);
    privateSize = le32(&data[size - 4]);
  }
  if (privateSize > data.size() - size)
    return refused = "a control's private data is out of range", 0;
  if (control.kind == Control::kBytes && privateSize) {
    auto *header = &data[size];
    auto length = privateSize >= kAbiHeaderSize ? le32(header + 8) : 0;
    if (privateSize < kAbiHeaderSize || le32(header) != kAbiMagic ||
        length > privateSize - kAbiHeaderSize)
      return refused = "a bytes control's data has no valid header", 0;
    control.parameter = le32(header + 4);
    control.data.assign(header + kAbiHeaderSize, header + kAbiHeaderSize + length);
  }
  return size + privateSize;
}

const char *parseWidgets(std::span<const uint8_t> data, uint32_t pipeline, uint32_t count,
                         Topology &topology) {
  size_t at = 0;
  for (uint32_t index = 0; index < count; ++index) {
    if (data.size() - at < kWidgetSize)
      return "a widget is cut short";
    auto *entry = &data[at];
    Widget widget;
    widget.type = le32(entry + 4);
    widget.name = name(entry + 8, kNameSize);
    widget.stream = name(entry + 8 + kNameSize, kNameSize);
    widget.pipeline = pipeline;
    auto controls = le32(entry + 124), privateSize = le32(entry + 128);
    if (privateSize > data.size() - at - kWidgetSize)
      return "a widget's private data is out of range";
    if (auto refused = parseTuples(data.subspan(at + kWidgetSize, privateSize), widget.tuples))
      return refused;
    at += kWidgetSize + privateSize;
    parseFormats(widget.tuples, kInputFormat, kInputBuffer, widget.word(kInputFormats),
                 widget.inputs);
    parseFormats(widget.tuples, kOutputFormat, kOutputBuffer, widget.word(kOutputFormats),
                 widget.outputs);
    for (uint32_t control = 0; control < controls; ++control) {
      Control parsed;
      const char *refused = nullptr;
      auto size = parseControl(data.subspan(at), parsed, refused);
      if (!size)
        return refused;
      widget.controls.push_back(std::move(parsed));
      at += size;
    }
    topology.widgets.push_back(std::move(widget));
  }
  return at == data.size() ? nullptr : "a widget block has data after its widgets";
}

const char *parseLinks(std::span<const uint8_t> data, uint32_t count, Topology &topology) {
  size_t at = 0;
  for (uint32_t index = 0; index < count; ++index) {
    if (data.size() - at < kLinkSize)
      return "a link is cut short";
    auto *entry = &data[at];
    Link link;
    link.id = le32(entry + 4);
    link.name = name(entry + 8, kNameSize);
    auto privateSize = le32(entry + kLinkPrivate);
    if (privateSize > data.size() - at - kLinkSize)
      return "a link's private data is out of range";
    if (auto refused = parseTuples(data.subspan(at + kLinkSize, privateSize), link.tuples))
      return refused;
    topology.links.push_back(std::move(link));
    at += kLinkSize + privateSize;
  }
  return nullptr;
}
} // namespace

const Tuple *Widget::find(uint32_t token) const {
  for (auto &tuple : tuples)
    if (tuple.token == token)
      return &tuple;
  return nullptr;
}

uint32_t Widget::word(uint32_t token, uint32_t fallback) const {
  auto *tuple = find(token);
  return tuple ? tuple->value : fallback;
}

const Widget *Topology::widget(std::string_view name) const {
  for (auto &each : widgets)
    if (each.name == name)
      return &each;
  return nullptr;
}

const Module *Image::module(const Uuid &uuid) const {
  for (auto &each : modules)
    if (each.uuid == uuid)
      return &each;
  return nullptr;
}

const char *parseImage(std::span<const uint8_t> file, unsigned library, Image &image) {
  image = {};
  if (file.size() < kExtendedHeaderSize || le32(file.data()) != kExtendedManifestId)
    return "the file has no extended manifest";
  auto extended = le32(file.data() + 4);
  if (extended < kExtendedHeaderSize || extended >= file.size())
    return "the extended manifest's length is out of range";
  image.payload = file.subspan(extended);
  auto payload = image.payload;
  if (payload.size() < kBinaryHeaderOffset + kBinaryHeaderSize)
    return "the image is too short for its binary header";
  auto *header = payload.data() + kBinaryHeaderOffset;
  auto headerLength = le32(header + 4);
  image.name = name(header + 8, 8);
  image.major = le16(header + 28);
  image.minor = le16(header + 30);
  image.hotfix = le16(header + 32);
  image.build = le16(header + 34);
  auto count = le32(header + 36);
  size_t modules = kBinaryHeaderOffset + headerLength;
  if (headerLength < kBinaryHeaderSize || count > 4096 ||
      modules + size_t{count} * kModuleSize > payload.size())
    return "the module entries are out of range";
  size_t configs = modules + size_t{count} * kModuleSize;
  for (uint32_t index = 0; index < count; ++index) {
    auto *entry = payload.data() + modules + size_t{index} * kModuleSize;
    Module module;
    module.id = index | library << kLibraryShift;
    module.name = name(entry + 4, 8);
    std::memcpy(module.uuid.data(), entry + 12, module.uuid.size());
    module.type = le32(entry + 28);
    auto offset = le16(entry + 68), number = le16(entry + 70);
    module.instances = le16(entry + 76);
    if (configs + (size_t{offset} + number) * kModuleConfigSize > payload.size())
      return "a module's configurations are out of range";
    for (unsigned at = offset; at < offset + number; ++at) {
      auto *config = payload.data() + configs + size_t{at} * kModuleConfigSize;
      module.configs.push_back({le32(config + 24), le32(config + 28), le32(config + 36)});
    }
    image.modules.push_back(std::move(module));
  }
  return nullptr;
}

const char *parseTopology(std::span<const uint8_t> file, Topology &topology) {
  topology = {};
  size_t at = 0;
  while (at < file.size()) {
    if (file.size() - at < kBlockHeaderSize || le32(&file[at]) != kTopologyMagic)
      return "a topology block has no valid header";
    auto headerSize = le32(&file[at + 16]), type = le32(&file[at + 12]);
    auto payloadSize = le32(&file[at + 24]), index = le32(&file[at + 28]);
    auto count = le32(&file[at + 32]);
    if (headerSize < kBlockHeaderSize || headerSize > file.size() - at ||
        payloadSize > file.size() - at - headerSize)
      return "a topology block's size is out of range";
    auto payload = file.subspan(at + headerSize, payloadSize);
    const char *refused = nullptr;
    if (type == kWidgetBlock) {
      refused = parseWidgets(payload, index, count, topology);
    } else if (type == kGraphBlock) {
      if (size_t{count} * kRouteSize > payload.size())
        return "a graph block's routes are out of range";
      for (uint32_t route = 0; route < count; ++route) {
        auto *entry = &payload[route * kRouteSize];
        topology.routes.push_back({name(entry + 2 * kNameSize, kNameSize), name(entry, kNameSize),
                                   name(entry + kNameSize, kNameSize), index});
      }
    } else if (type == kBackEndBlock) {
      refused = parseLinks(payload, count, topology);
    } else if (type == kMixerBlock || type == kBytesBlock || type == kEnumBlock) {
      // Controls of no widget, which no pipeline here uses.
    }
    if (refused)
      return refused;
    at += headerSize + payloadSize;
  }
  for (auto &route : topology.routes)
    if (!topology.widget(route.source) || !topology.widget(route.sink))
      return "a route names a widget the topology does not have";
  return nullptr;
}

} // namespace desktop::intelaudio::sof
