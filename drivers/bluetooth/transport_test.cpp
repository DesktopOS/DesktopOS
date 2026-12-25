/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth transport tests
 *   Desktop Drivers
 **********************************************************/
// What the USB transport and the Intel loader do that the build machine can check: reassembling
// packets from the pieces USB carries them in, voice from pieces that may be lost, counting the
// connections that decide whether the controller may be suspended, the Secure Send fragments an
// Intel firmware file becomes, reading Read Version's TLV form and the file names it gives. Given
// the paths of installed .sfi and .ddc files, also plans those. See drivers/bluetooth.md.
#include "intel_firmware.h"
#include "links.h"
#include "reassembler.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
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

void testVoice() {
  constexpr uint16_t kHandle = 0x0101;
  auto packet = [](uint8_t status, uint8_t fill) {
    std::vector<uint8_t> bytes(27, fill);
    bytes[0] = 0x01;
    bytes[1] = static_cast<uint8_t>(0x01 | (status << 4));
    bytes[2] = 24;
    return bytes;
  };
  VoiceReassembler voice;
  voice.follow(kHandle);
  Packets got;
  auto deliver = [&](const uint8_t *bytes, size_t length) {
    got.emplace_back(bytes, bytes + length);
  };
  // A packet in three pieces, of which `lose` are lost.
  auto send = [&](const std::vector<uint8_t> &bytes, std::vector<size_t> lose) {
    for (size_t piece = 0; piece < 3; ++piece) {
      if (std::ranges::find(lose, piece) != lose.end()) {
        voice.lost(deliver);
      } else {
        voice.take(bytes.data() + 9 * piece, 9, deliver);
      }
    }
  };
  voice.lost(deliver);
  check(got.empty(), "voice lost before any came is not made up");
  send(packet(0, 1), {});
  voice.take(nullptr, 0, deliver);
  send(packet(1, 2), {});
  check(got == Packets({packet(0, 1), packet(1, 2)}), "voice packets in three pieces each");

  for (const auto &lose : std::vector<std::vector<size_t>>{{0}, {1}, {2}, {0, 1}, {0, 1, 2}}) {
    got.clear();
    send(packet(0, 3), lose);
    send(packet(0, 4), {});
    check(got == Packets({packet(2, 0), packet(0, 4)}),
          "a voice packet that lost a piece is one with no data, and the next is whole");
  }

  // Two in one piece, and one of another link's.
  got.clear();
  auto two = packet(0, 5), second = packet(0, 6);
  two.insert(two.end(), second.begin(), second.end());
  voice.take(two.data(), two.size(), deliver);
  auto other = packet(0, 7);
  other[0] = 0x02;
  voice.take(other.data(), other.size(), deliver);
  check(got == Packets({packet(0, 5), second}), "voice packets joined, and another link's");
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

// A file with both headers: the RSA one as testPlan makes it, then an ECDSA one, then commands.
std::vector<uint8_t> bothHeaders() {
  std::vector<uint8_t> file(intel::kRsaHeader + intel::kEcdsaHeader, 0xbb);
  file[8] = 0x00;
  file[9] = 0x00;
  file[10] = 0x01;
  file[11] = 0x00;
  file[intel::kRsaHeader] = intel::kEcdsaHeaderType;
  file[intel::kRsaHeader + 8] = 0x00;
  file[intel::kRsaHeader + 9] = 0x00;
  file[intel::kRsaHeader + 10] = 0x02;
  file[intel::kRsaHeader + 11] = 0x00;
  command(file, intel::kWriteBootParams, {0x00, 0x10, 0x20, 0x00, 7, 30, 25, 0, 0});
  return file;
}

void testPlanBoth() {
  auto file = bothHeaders();
  auto ecdsa = intel::plan(file, intel::Signature::kEcdsaOfBoth);
  check(ecdsa.has_value(), "a file with both headers is planned for ECDSA");
  if (ecdsa) {
    std::vector<intel::Fragment> expected{
        {intel::kFragmentCss, 644, 128},
        {intel::kFragmentPublicKey, 772, 96},
        {intel::kFragmentSignature, 868, 96},
        {intel::kFragmentData, 964, 12},
    };
    check(ecdsa->fragments == expected, "the ECDSA header, then the commands after both");
    check((ecdsa->bootAddress == 0x00201000) && (ecdsa->build == 7) && (ecdsa->week == 30) &&
              (ecdsa->year == 25),
          "the boot address comes from the commands after both headers");
  }

  auto rsa = intel::plan(file, intel::Signature::kRsaOfBoth);
  check(rsa.has_value(), "a file with both headers is planned for RSA");
  if (rsa) {
    std::vector<intel::Fragment> expected{
        {intel::kFragmentCss, 0, 0x80},        {intel::kFragmentPublicKey, 0x80, 252},
        {intel::kFragmentPublicKey, 0x17c, 4}, {intel::kFragmentSignature, 0x184, 252},
        {intel::kFragmentSignature, 0x280, 4}, {intel::kFragmentData, 964, 12},
    };
    check(rsa->fragments == expected, "the RSA header, then the commands after both");
  }

  auto rsaOnly = std::vector<uint8_t>(file.begin(), file.begin() + intel::kRsaHeader);
  command(rsaOnly, intel::kWriteBootParams, {0x00, 0x10, 0x20, 0x00, 7, 30, 25, 0, 0});
  check(!intel::plan(rsaOnly, intel::Signature::kEcdsaOfBoth),
        "a file with an RSA header alone is refused for ECDSA");
  auto wrongVersion = file;
  wrongVersion[intel::kRsaHeader + 10] = 0x01;
  check(!intel::plan(wrongVersion, intel::Signature::kRsaOfBoth),
        "a file whose second header is not ECDSA is refused");
}

void tlv(std::vector<uint8_t> &bytes, uint8_t type, std::vector<uint8_t> value) {
  bytes.push_back(type);
  bytes.push_back(static_cast<uint8_t>(value.size()));
  bytes.insert(bytes.end(), value.begin(), value.end());
}

void testVersion() {
  // A BlazarIW's bootloader, with a made-up device address and a type this does not read.
  std::vector<uint8_t> bytes;
  tlv(bytes, 0x10, {0x01, 0x09, 0x08, 0x01});
  tlv(bytes, 0x11, {0x10, 0x2a, 0x00, 0x01});
  tlv(bytes, 0x12, {0x00, 0x37, 0x22, 0x00});
  tlv(bytes, 0x1c, {0x01});
  tlv(bytes, 0x1d, {0x2d, 0x19});
  tlv(bytes, 0x1e, {0x01});
  tlv(bytes, 0x1f, {0x0a, 0x00, 0x00, 0x00});
  tlv(bytes, 0x28, {0x01});
  tlv(bytes, 0x2b, {0x01});
  tlv(bytes, 0x2d, {0x03, 0x00, 0x00});
  tlv(bytes, 0x2f, {0x01});
  tlv(bytes, 0x30, {0x01, 0x02, 0x03, 0x04, 0x05, 0x06});
  tlv(bytes, 0x99, {0xaa, 0xbb, 0xcc});
  auto version = intel::parseVersion(bytes.data(), bytes.size());
  check(version.has_value(), "a bootloader's version is read");
  if (!version) {
    return;
  }
  check((version->platform() == 0x37) && (version->variant() == 0x22),
        "the platform and hardware variant come from the CNVi Bluetooth ID");
  check((version->imageType == intel::kImageBootloader) && (version->sbeType == 1) &&
            (version->apiLock == 1) && (version->minimumBuild == 3) &&
            (version->buildNumber == 10) && (version->timestamp == 0x192d),
        "the image, secure boot engine, locks and builds are read");
  check(intel::packedTop(version->cnviTop) == 0x1190, "the CNVi type and step as named");
  check(intel::firmwareName(*version, "sfi") == "ibt-1190-01a1-iml.sfi",
        "a bootloader loads the intermediate loader");

  // The intermediate loader names the operational firmware.
  tlv(bytes, 0x50, {'p', 'c', 'i', 0, 0, 0, 0, 0});
  version = intel::parseVersion(bytes.data(), bytes.size());
  check(version && (version->firmwareId == "pci"), "the firmware ID ends at its first zero");
  if (version) {
    version->imageType = intel::kImageIntermediate;
    check(intel::firmwareName(*version, "ddc") == "ibt-1190-01a1-pci.ddc",
          "the intermediate loader names the firmware by its ID");
    version->firmwareId.clear();
    check(intel::firmwareName(*version, "sfi") == "ibt-1190-01a1.sfi",
          "without an ID, the firmware is named by CNVi and CNVr alone");
  }

  auto truncated = bytes;
  truncated.pop_back();
  check(!intel::parseVersion(truncated.data(), truncated.size()),
        "a value running past the end is refused");
  std::vector<uint8_t> short_;
  tlv(short_, 0x12, {0x00, 0x37});
  check(!intel::parseVersion(short_.data(), short_.size()),
        "a value shorter than its type needs is refused");
}

void testRecords() {
  std::vector<uint8_t> ddc{0x03, 0x28, 0x01, 0x18, 0x04, 0x29, 0x01, 0x03, 0x00};
  auto found = intel::records(ddc);
  check(found && (found->size() == 2) && ((*found)[1].offset == 4) && ((*found)[1].length == 5),
        "a device configuration is split into its records");
  check(!intel::records({0x03, 0x28, 0x01}), "a record running past the end is refused");
  check(!intel::records({0x01, 0x28}), "a record without an ID and value is refused");
}

std::vector<uint8_t> readAll(const char *path) {
  std::ifstream stream(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(stream)),
                              std::istreambuf_iterator<char>());
}

// Checks a plan of an installed file: that it sends every byte but `unsent` once, in fragments
// Secure Send takes.
void checkInstalled(const char *path, const std::vector<uint8_t> &file,
                    const std::optional<intel::Plan> &made, size_t unsent, const char *which) {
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
  check(sent == file.size() - unsent, "every byte of the header checked and the commands is sent");
  check(small && aligned, "fragments fit Secure Send, and runs of commands are aligned");
  printf("%s (%s): %zu fragments, boot address %08x, build %u week %u 20%02u.\n", path, which,
         made->fragments.size(), made->bootAddress, made->build, made->week, made->year);
}

void testInstalled(const char *path) {
  auto file = readAll(path);
  check(!file.empty(), "the installed file is readable");
  std::string name = path;
  if (name.ends_with(".ddc")) {
    auto found = intel::records(file);
    check(found.has_value(), "the installed device configuration is whole records");
    printf("%s: %zu record(s).\n", path, found ? found->size() : 0);
    return;
  }
  // A file with an ECDSA header after its RSA one is sent with either; the four bytes after the
  // RSA key are never sent, nor the header not checked.
  if ((file.size() > intel::kRsaHeader) && (file[intel::kRsaHeader] == intel::kEcdsaHeaderType)) {
    checkInstalled(path, file, intel::plan(file, intel::Signature::kEcdsaOfBoth), intel::kRsaHeader,
                   "ECDSA");
    checkInstalled(path, file, intel::plan(file, intel::Signature::kRsaOfBoth),
                   4 + intel::kEcdsaHeader, "RSA");
  } else {
    checkInstalled(path, file, intel::plan(file), 4, "RSA");
  }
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

  // A voice link, which is kept apart.
  check(take({0x03, 0x0b, 0x00, 0x03, 0x00, 1, 2, 3, 4, 5, 6, 0x01, 0x00}), "a connection again");
  check(!take({0x2c, 0x11, 0x0d, 0x01, 0x01}) && !links.voice(), "a voice link that failed");
  check(!take({0x2c, 0x11, 0x00, 0x01, 0x01}) && (links.voice() == 0x0101) && (links.size() == 1),
        "a voice link does not count");
  check(!take({0x05, 0x04, 0x00, 0x01, 0x01, 0x13}) && !links.voice(), "nor when it ends");

  check(take({0x3e, 0x13, 0x29, 0x00, 0x40, 0x00}), "the second enhanced event counts");
  links.clear();
  check(links.empty(), "a reset ends them all");
}
} // namespace

int main(int argc, char *argv[]) {
  testReassembly();
  testVoice();
  testLinks();
  testPlan();
  testPlanBoth();
  testVersion();
  testRecords();
  for (int i = 1; i < argc; ++i) {
    testInstalled(argv[i]);
  }
  return failures ? 1 : 0;
}
