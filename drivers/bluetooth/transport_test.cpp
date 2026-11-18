/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth transport tests
 *   Desktop Drivers
 **********************************************************/
// What the USB transport and the Intel loader do that the build machine can check, since no
// emulator offers a USB Bluetooth controller: reassembling packets from the pieces USB carries them
// in, counting the connections that decide whether the controller may be suspended, and the Secure
// Send fragments an Intel firmware file becomes. Given the path of an installed
// .sfi file, also plans that. See drivers/bluetooth.md.
#include "intel_firmware.h"
#include "links.h"
#include "reassembler.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
using namespace desktop::bluetooth;

int failures = 0;

void check(bool held, const char *what) {
  if (!held) {
    fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

using Packets = std::vector<std::vector<uint8_t>>;

Packets feed(Reassembler &reassembler, const std::vector<std::vector<uint8_t>> &pieces) {
  Packets out;
  for (const auto &piece : pieces) {
    reassembler.take(piece.data(), piece.size(), [&](const uint8_t *bytes, size_t length) {
      out.emplace_back(bytes, bytes + length);
    });
  }
  return out;
}

void testReassembly() {
  // An event longer than an interrupt packet arrives in two.
  std::vector<uint8_t> event{0x0e, 68};
  for (uint8_t i = 0; i < 68; ++i) {
    event.push_back(i);
  }
  auto events = Reassembler::events();
  auto got = feed(events, {{event.begin(), event.begin() + 64}, {event.begin() + 64, event.end()}});
  check(got == Packets{event}, "an event in two packets is one event");

  // Two events in one piece, and a header split across pieces.
  std::vector<uint8_t> first{0x0f, 4, 0, 1, 5, 0xfc};
  std::vector<uint8_t> second{0xff, 1, 0x06};
  std::vector<uint8_t> both(first);
  both.insert(both.end(), second.begin(), second.end());
  got = feed(events, {{both.begin(), both.end() - 2}, {both.end() - 2, both.end()}});
  check(got == Packets({first, second}), "events joined in a piece and split mid-header part");

  // An event with no parameters.
  got = feed(events, {{0x13, 0}});
  check(got == Packets{{0x13, 0}}, "an event with no parameters");

  // ACL packets with two-byte lengths, one ending where the next transfer starts.
  std::vector<uint8_t> acl{0x00, 0x20, 0x2c, 0x01};
  for (unsigned i = 0; i < 300; ++i) {
    acl.push_back(static_cast<uint8_t>(i));
  }
  std::vector<uint8_t> small{0x00, 0x20, 0x03, 0x00, 1, 2, 3};
  std::vector<uint8_t> stream(acl);
  stream.insert(stream.end(), small.begin(), small.end());
  auto aclIn = Reassembler::acl();
  got = feed(aclIn, {{stream.begin(), stream.begin() + 64},
                     {stream.begin() + 64, stream.begin() + 302},
                     {stream.begin() + 302, stream.end()}});
  check(got == Packets({acl, small}), "ACL packets across and within transfers");

  aclIn.take(acl.data(), 3, [](const uint8_t *, size_t) {});
  aclIn.clear();
  got = feed(aclIn, {small});
  check(got == Packets{small}, "a cleared reassembler drops a partial packet");
}

void command(std::vector<uint8_t> &file, uint16_t opcode, std::vector<uint8_t> parameters) {
  file.push_back(static_cast<uint8_t>(opcode));
  file.push_back(static_cast<uint8_t>(opcode >> 8));
  file.push_back(static_cast<uint8_t>(parameters.size()));
  file.insert(file.end(), parameters.begin(), parameters.end());
}

void testPlan() {
  std::vector<uint8_t> file(intel::kRsaHeader, 0xaa);
  file[8] = 0x00;
  file[9] = 0x00;
  file[10] = 0x01;
  file[11] = 0x00;
  // Write Boot Params, 12 bytes with its header: a run of its own.
  command(file, intel::kWriteBootParams, {0x00, 0x08, 0x04, 0x00, 201, 12, 24, 0, 0});
  // 3 + 253 = 256 bytes: one run, longer than a fragment.
  command(file, 0xfc8e, std::vector<uint8_t>(253, 0x11));
  // 3 + 2 then 3 + 0 = 8 bytes: a run of two commands.
  command(file, 0xfc8e, {1, 2});
  command(file, 0xfc02, {});

  auto made = intel::plan(file);
  check(made.has_value(), "a well-formed file is planned");
  if (!made) {
    return;
  }
  std::vector<intel::Fragment> expected{
      {intel::kFragmentCss, 0, 0x80},        {intel::kFragmentPublicKey, 0x80, 252},
      {intel::kFragmentPublicKey, 0x17c, 4}, {intel::kFragmentSignature, 0x184, 252},
      {intel::kFragmentSignature, 0x280, 4}, {intel::kFragmentData, 644, 12},
      {intel::kFragmentData, 656, 252},      {intel::kFragmentData, 908, 4},
      {intel::kFragmentData, 912, 8},
  };
  check(made->fragments == expected, "the header, then aligned runs split at 252 bytes");
  check((made->bootAddress == 0x00040800) && (made->build == 201) && (made->week == 12) &&
            (made->year == 24),
        "the boot address and build come from Write Boot Params");

  auto unaligned = file;
  command(unaligned, 0xfc02, {7, 8});
  check(!intel::plan(unaligned), "a file ending partway through a run is refused");

  auto truncated = file;
  truncated.pop_back();
  check(!intel::plan(truncated), "a file ending partway through a command is refused");

  auto unsigned_ = file;
  unsigned_[10] = 0x02;
  check(!intel::plan(unsigned_), "a file without an RSA header is refused");
}

void testInstalled(const char *path) {
  std::ifstream stream(path, std::ios::binary);
  std::vector<uint8_t> file((std::istreambuf_iterator<char>(stream)),
                            std::istreambuf_iterator<char>());
  check(!file.empty(), "the installed firmware is readable");
  auto made = intel::plan(file);
  check(made.has_value(), "the installed firmware is planned");
  if (!made) {
    return;
  }
  size_t sent = 0;
  bool small = true;
  bool aligned = true;
  for (const auto &fragment : made->fragments) {
    sent += fragment.length;
    small = small && (fragment.length <= intel::kLongestFragment);
    aligned = aligned && ((fragment.type != intel::kFragmentData) || !(fragment.length % 4));
  }
  check(sent == file.size() - 4, "every byte but the four after the key is sent once");
  check(small && aligned, "fragments fit Secure Send, and runs of commands are aligned");
  printf("%s: %zu fragments, boot address %08x, build %u week %u 20%02u.\n", path,
         made->fragments.size(), made->bootAddress, made->build, made->week, made->year);
}
void testLinks() {
  Links links;
  auto take = [&](std::vector<uint8_t> event) { return links.take(event.data(), event.size()); };

  // From the laptop's HCI dump: the mouse connecting through the LE Enhanced Connection Complete,
  // on handle 0x0e01.
  check(take({0x3e, 0x1f, 0x0a, 0x00, 0x01, 0x0e, 0x00, 0x01, 0x17, 0x38, 0xbf,
              0xa2, 0xfe, 0xfb, 0,    0,    0,    0,    0,    0,    0,    0,
              0,    0,    0,    0,    0x24, 0x00, 0x00, 0x00, 0x2a, 0x00, 0x00}),
        "an LE enhanced connection counts");
  check(links.size() == 1, "one connection");
  check(!take({0x3e, 0x13, 0x01, 0x00, 0x01, 0x0e}), "the same handle again is not another");

  // A Classic connection, then a failed LE one, which does not count.
  check(take({0x03, 0x0b, 0x00, 0x02, 0x00, 1, 2, 3, 4, 5, 6, 0x01, 0x00}),
        "a Classic connection counts");
  check(!take({0x3e, 0x13, 0x01, 0x3e, 0x03, 0x00}), "a failed connection does not count");
  check(!take({0x3e, 0x02, 0x29, 0x00}), "a truncated event does not count");
  check(links.size() == 2, "two connections");

  // Disconnections, the flags above the handle ignored, and one for an unknown handle.
  check(take({0x05, 0x04, 0x00, 0x01, 0x3e, 0x13}), "a disconnection ends one");
  check(!take({0x05, 0x04, 0x00, 0x07, 0x00, 0x13}), "an unknown handle ends nothing");
  check(!take({0x05, 0x04, 0x0c, 0x02, 0x00, 0x13}), "a failed disconnection ends nothing");
  check(take({0x05, 0x04, 0x00, 0x02, 0x00, 0x13}), "the Classic one ends");
  check(links.empty(), "none left");

  check(take({0x3e, 0x13, 0x29, 0x00, 0x40, 0x00}), "the second enhanced event counts");
  links.clear();
  check(links.empty(), "a reset ends them all");
}
} // namespace

int main(int argc, char *argv[]) {
  testReassembly();
  testLinks();
  testPlan();
  if (argc > 1) {
    testInstalled(argv[1]);
  }
  return failures ? 1 : 0;
}
