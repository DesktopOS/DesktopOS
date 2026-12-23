/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB camera descriptor and picture tests
 **********************************************************/
#include "frames.h"
#include "uvc.h"

#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

namespace {
using namespace desktop::usb_video;
using Bytes = std::vector<uint8_t>;

void put(Bytes &into, std::initializer_list<int> bytes) {
  for (auto byte : bytes) {
    into.push_back(static_cast<uint8_t>(byte));
  }
}

void put32(Bytes &into, uint32_t value) {
  for (int byte = 0; byte < 4; ++byte) {
    into.push_back(static_cast<uint8_t>(value >> (8 * byte)));
  }
}

// A frame descriptor of `type`, with discrete intervals.
void putFrame(Bytes &into, int type, int index, int width, int height,
              const std::vector<uint32_t> &intervals) {
  put(into, {static_cast<int>(26 + intervals.size() * 4), 0x24, type, index, 0, width & 0xff,
             width >> 8, height & 0xff, height >> 8});
  put32(into, 1000000);
  put32(into, 2000000);
  put32(into, static_cast<uint32_t>(width * height * 2));
  put32(into, intervals.at(0));
  into.push_back(static_cast<uint8_t>(intervals.size()));
  for (auto interval : intervals) {
    put32(into, interval);
  }
}

void putUncompressed(Bytes &into, int index, int frames, std::initializer_list<int> code,
                     int variant = 0) {
  put(into, {27, 0x24, 0x04, index, frames});
  put(into, code);
  put(into, {variant, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71});
  put(into, {16, 1, 0, 0, 0, 0});
}

// A laptop's color camera: Motion JPEG at two sizes, then YUY2 at one, with an H.264 format between
// them that the driver passes over, frames and all.
Bytes colorCamera() {
  Bytes bytes;
  put(bytes, {14, 0x24, 0x01, 3, 0, 0, 0x81, 0, 3, 0, 0, 0, 1, 0});
  put(bytes, {11, 0x24, 0x06, 1, 2, 1, 1, 0, 0, 0, 0});
  putFrame(bytes, 0x07, 1, 1280, 720, {333333, 666666});
  putFrame(bytes, 0x07, 2, 640, 480, {333333});
  put(bytes, {6, 0x24, 0x0d, 1, 1, 4});
  put(bytes, {28, 0x24, 0x10, 2, 1,    'H',  '2',  '6', '4', 0, 0, 0x10, 0, 0x80,
              0,  0,    0xaa, 0, 0x38, 0x9b, 0x71, 16,  1,   0, 0, 0,    0, 1});
  put(bytes, {30, 0x24, 0x11, 1,    0, 0, 5, 0xd0, 2, 0, 0, 0,    0,    0, 0,
              0,  0,    0x15, 0x16, 5, 0, 1, 0,    0, 0, 0, 0x15, 0x16, 5, 0});
  putUncompressed(bytes, 3, 1, {'Y', 'U', 'Y', '2'});
  putFrame(bytes, 0x05, 1, 640, 480, {333333, 500000, 1000000});
  put(bytes, {6, 0x24, 0x0d, 1, 1, 1});
  return bytes;
}

void testStreaming() {
  StreamingInterface parsed;
  assert(parseStreaming(colorCamera(), parsed));
  assert(parsed.endpoint == 0x81);
  assert(parsed.formats.size() == 3);

  const auto &large = parsed.formats[0];
  assert(large.encoding == Encoding::kMjpeg && large.width == 1280 && large.height == 720);
  assert(large.formatIndex == 1 && large.frameIndex == 1 && !large.bt709 && !large.infrared);
  assert((large.intervals == std::vector<uint32_t>{333333, 666666}));
  assert(large.exactSize() == 0 && large.capacity() == 1280u * 720 * 2);
  assert(large.nearest(33333) == 333333 && large.nearest(1000000) == 666666);

  const auto &raw = parsed.formats[2];
  assert(raw.encoding == Encoding::kYuyv && raw.formatIndex == 3 && raw.frameIndex == 1);
  assert(raw.bt709 && raw.exactSize() == 640u * 480 * 2 && raw.intervals.size() == 3);

  // Cut anywhere, it is read as far as it goes.
  auto whole = colorCamera();
  for (size_t length = 0; length < whole.size(); ++length) {
    Bytes part(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(length));
    (void)parseStreaming(part, parsed);
    assert(parsed.formats.size() <= 3);
  }

  // No input header, no camera.
  Bytes headless(whole.begin() + 14, whole.end());
  assert(!parseStreaming(headless, parsed));
}

void testInfrared() {
  Bytes bytes;
  put(bytes, {14, 0x24, 0x01, 1, 0, 0, 0x83, 0, 3, 0, 0, 0, 1, 0});
  putUncompressed(bytes, 1, 1, {50, 0, 0, 0}, 2);
  putFrame(bytes, 0x05, 1, 640, 360, {333333});
  StreamingInterface parsed;
  assert(parseStreaming(bytes, parsed));
  assert(parsed.formats.size() == 1 && parsed.formats[0].infrared);
  assert(parsed.formats[0].encoding == Encoding::kGray);
  assert(parsed.formats[0].exactSize() == 640u * 360);

  // A range of intervals rather than a list.
  Bytes range;
  put(range, {14, 0x24, 0x01, 1, 0, 0, 0x83, 0, 3, 0, 0, 0, 1, 0});
  putUncompressed(range, 1, 1, {'N', 'V', '1', '2'});
  put(range, {38, 0x24, 0x05, 1, 0, 0x40, 1, 0xf0, 0});
  put32(range, 1);
  put32(range, 1);
  put32(range, 320 * 240 * 3 / 2);
  put32(range, 333333);
  range.push_back(0);
  put32(range, 333333);
  put32(range, 1000000);
  put32(range, 1);
  assert(parseStreaming(range, parsed));
  assert(parsed.formats.at(0).exactSize() == 320u * 240 * 3 / 2);
  assert(parsed.formats[0].intervals.front() == 333333);
  assert(parsed.formats[0].intervals.back() == 1000000);
}

void testControl() {
  Bytes bytes;
  put(bytes, {14, 0x24, 0x01, 0x50, 0x01, 0x40, 0, 0, 0x6c, 0xdc, 2, 2, 1, 3});
  put(bytes, {9, 0x24, 0x03, 3, 1, 1, 0, 2, 0});
  ControlInterface parsed;
  assert(parseControl(bytes, parsed));
  assert(parsed.version == 0x0150);
  assert((parsed.streaming == std::vector<uint8_t>{1, 3}));
  assert(!parseControl(Bytes(bytes.begin() + 14, bytes.end()), parsed));
}

void testProbe() {
  assert(probeLength(0x0100) == 26 && probeLength(0x0110) == 34 && probeLength(0x0150) == 48);
  Bytes bytes(34, 0xee);
  writeProbe(bytes, {2, 1, 333333, 0, 0});
  assert(bytes[0] == 1 && bytes[1] == 0 && bytes[2] == 2 && bytes[3] == 1 && bytes[8] == 0xee);
  bytes[18] = 0x00;
  bytes[19] = 0x10;
  bytes[20] = bytes[21] = 0;
  bytes[22] = 0x00;
  bytes[23] = 0x0c;
  bytes[24] = bytes[25] = 0;
  Probe probe;
  assert(readProbe(bytes, probe));
  assert(probe.formatIndex == 2 && probe.frameIndex == 1 && probe.interval == 333333);
  assert(probe.largestFrame == 4096 && probe.largestPayload == 3072);
  assert(!readProbe(std::span(bytes).first(25), probe));
}

void testSettings() {
  std::vector<Setting> settings{{0, 0}, {1, 128}, {2, 1024}, {3, 3072}, {4, 2048}};
  auto chosen = chooseSettings(settings, 1500);
  assert(chosen.size() == 3);
  assert(chosen[0].number == 4 && chosen[1].number == 3 && chosen[2].number == 2);
  chosen = chooseSettings(settings, 5000);
  assert(chosen.size() == 1 && chosen[0].number == 3);
  assert(chooseSettings({{0, 0}}, 100).empty());

  assert(bulkTransferSize(16384, 512, 65536) == 16384);
  assert(bulkTransferSize(100, 512, 65536) == 512);
  assert(bulkTransferSize(131072, 512, 65536) == 65536);
  assert(bulkTransferSize(98304, 512, 65536) == 49152);
  assert(bulkTransferSize(512 * 257, 512, 65536) == 512);

  // A picture a payload, with its header.
  assert(bulkTransferSize(1920 * 1080 * 2 + 12, 512, 65536) == 65536);
}

struct Sink : FrameSink {
  uint8_t *begin() override {
    ++begun;
    return memory.data();
  }
  void finish(size_t length, bool whole) override {
    pictures.emplace_back(memory.begin(), memory.begin() + static_cast<ptrdiff_t>(length));
    wholes.push_back(whole);
  }
  Bytes memory = Bytes(64);
  int begun = 0;
  std::vector<Bytes> pictures;
  std::vector<bool> wholes;
};

Bytes packet(int flags, std::initializer_list<int> data) {
  Bytes bytes{2, static_cast<uint8_t>(flags | 0x80)};
  put(bytes, data);
  return bytes;
}

void testPictures() {
  Sink sink;
  FrameAssembler frames(sink, 64, 0);

  // Two payloads and the end marked, then more with the same frame ID, which is nothing.
  frames.payload(packet(0, {0xff, 0xd8, 1}));
  frames.payload({});
  frames.payload(packet(2, {2, 3}));
  frames.payload(packet(0, {9, 9}));
  assert(sink.pictures.size() == 1 && sink.wholes[0]);
  assert((sink.pictures[0] == Bytes{0xff, 0xd8, 1, 2, 3}));

  // The end unmarked: the next picture's first payload ends it.
  frames.payload(packet(1, {0xff, 0xd8, 4, 5, 6}));
  frames.payload(packet(0, {0xff, 0xd8, 7, 8, 9}));
  assert(sink.pictures.size() == 2 && sink.wholes[1] && sink.begun == 3);

  // One lost payload, and one the camera says is bad.
  frames.lost();
  frames.payload(packet(2, {1}));
  assert(sink.pictures.size() == 3 && !sink.wholes[2]);
  frames.payload(packet(1 | 0x40, {0xff, 0xd8, 7, 8, 9}));
  frames.payload(packet(1 | 2, {1}));
  assert(sink.pictures.size() == 4 && !sink.wholes[3]);

  // A picture whose start was lost is not one.
  frames.payload(packet(2, {1, 2, 3, 4, 5}));
  assert(sink.pictures.size() == 5 && !sink.wholes[4]);

  // Headers that lie.
  frames.payload(Bytes{1, 0x80});
  frames.payload(Bytes{12, 0x81, 0});
  assert(sink.begun == 5);
}

void testUncompressed() {
  Sink sink;
  FrameAssembler frames(sink, 8, 8);
  frames.payload(packet(0, {1, 2, 3, 4}));
  frames.payload(packet(2, {5, 6, 7, 8}));
  assert(sink.wholes.at(0) && sink.pictures[0].size() == 8);
  frames.payload(packet(1 | 2, {1, 2, 3, 4}));
  assert(!sink.wholes.at(1));

  // More than fits is cut, and is not whole.
  frames.payload(packet(2, {1, 2, 3, 4, 5, 6, 7, 8, 9}));
  assert(!sink.wholes.at(2) && sink.pictures[2].size() == 8);
}

void testBulk() {
  Sink sink;
  FrameAssembler frames(sink, 64, 0);

  // One payload of 10 bytes in transfers of 4, ended by a short one.
  frames.bulk(Bytes{2, 0x82, 0xff, 0xd8}, 4, 100);
  frames.bulk(Bytes{1, 2, 3, 4}, 4, 100);
  frames.bulk(Bytes{5, 6}, 4, 100);
  assert(sink.pictures.size() == 1 && sink.wholes[0]);
  assert((sink.pictures[0] == Bytes{0xff, 0xd8, 1, 2, 3, 4, 5, 6}));

  // Payloads of 8 bytes, each two full transfers.
  frames.bulk(Bytes{2, 0x81, 0xff, 0xd8}, 4, 8);
  frames.bulk(Bytes{1, 2, 3, 4}, 4, 8);
  frames.bulk(Bytes{2, 0x83, 5, 6}, 4, 8);
  frames.bulk(Bytes{7, 8, 9, 10}, 4, 8);
  assert(sink.pictures.size() == 2 && sink.wholes[1] && sink.pictures[1].size() == 12);
}
} // namespace

int main() {
  testStreaming();
  testInfrared();
  testControl();
  testProbe();
  testSettings();
  testPictures();
  testUncompressed();
  testBulk();
  printf("USB camera tests passed.\n");
  return 0;
}
