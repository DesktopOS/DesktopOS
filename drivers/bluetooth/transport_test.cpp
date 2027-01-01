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
// Intel firmware file becomes, reading Read Version's TLV form and the file names it gives, and
// what a Broadcom controller says it is, is set up with, and shares its rings by. Given the paths
// of installed .sfi and .ddc files, also plans those. See drivers/bluetooth.md.
#include "broadcom_firmware.h"
#include "broadcom_rings.h"
#include "intel_firmware.h"
#include "links.h"
#include "reassembler.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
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

std::vector<uint8_t> bytesOf(std::string_view text) { return {text.begin(), text.end()}; }

void testBroadcomSetup() {
  using namespace std::string_view_literals;
  // A record of another kind, then the system vendor's: the chip's parameters and the board's.
  auto otp = bytesOf("\x80\x02zz\x15\x1e\x08\0\0\0 s=C2 x=\0 M=abc V=u m=1.4\0\0\0"sv);
  auto chip = broadcom::readOtp(otp);
  check(chip && (chip->stepping == "c2") && (chip->vendor == "u"), "what a Broadcom chip is");
  auto other = otp;
  other[6] = 9;
  check(!broadcom::readOtp(other), "a vendor's record of another kind");
  check(!broadcom::readOtp(std::span(otp).first(20)), "a record that is cut off");
  check(!broadcom::readOtp(bytesOf("\x15\x0d\x08\0\0\0s=C2\0V u\0"sv)),
        "a parameter with no value");
  check(!broadcom::readOtp({}), "no record");
  if (chip) {
    auto names = broadcom::fileNames(0x4387, *chip, "apple,madagascar", "bin");
    check(names[0] == "brcm/brcmbt4387c2-apple,madagascar-u.bin", "its firmware's name");
    check(names[1] == "brcm/brcmbt4387c2-apple,madagascar.bin", "its name for any antennas");
  }

  // Three blocks: two whole ones and one filled up.
  std::vector<uint8_t> data(0xe6 * 2 + 5, 0xaa);
  auto commands = broadcom::calibrationCommands(data);
  auto last = commands.empty() ? std::vector<uint8_t>() : commands.back();
  check((commands.size() == 3) && (commands[0].size() == 3 + 0xe9) && (commands[0][0] == 0x97) &&
            (commands[0][1] == 0xfd) && (commands[0][2] == 0xe9) && (commands[0][3] == 3) &&
            (commands[0][4] == 2) && (commands[0][5] == 0) && (last[4] == 0) &&
            (last[10] == 0xaa) && (last[11] == 0) && (last.size() == 3 + 0xe9),
        "calibration in blocks");
  commands = broadcom::boardCommands(std::vector<uint8_t>(0xcf, 1));
  check((commands.size() == 1) && (commands[0].size() == 3 + 0xd1) && (commands[0][3] == 0) &&
            (commands[0][5] == 1),
        "a board's settings in one block");

  check(broadcom::isDefaultAddress(0x4387, bytesOf("\x93\x76\0\x11\x87\x43"sv)),
        "an address every chip has");
  check(!broadcom::isDefaultAddress(0x4387, bytesOf("\x93\x76\1\x11\x87\x43"sv)),
        "an address of its own");

  // LE Coded is bit 11 of the features, and the PHYs' upper bits are the controller's own.
  auto features = bytesOf("\x0e\x0c\x01\x03\x20\0\xff\xff\xff\xff\xff\xff\xff\xff"sv);
  auto corrected = features;
  broadcom::correctEvent(corrected);
  features[7] = 0xf7;
  check(corrected == features, "a controller without LE Coded");
  std::vector<uint8_t> report(4 + 2 * 24 + 3, 0xff);
  report[0] = 0x3e;
  report[1] = static_cast<uint8_t>(report.size() - 2);
  report[2] = 0x0d;
  report[3] = 2;
  report[4 + 23] = 3;
  report[4 + 27 + 23] = 0;
  auto masked = report;
  for (size_t at : {13, 14, 40, 41}) {
    masked[at] = 0x1f;
  }
  broadcom::correctEvent(report);
  check(report == masked, "the PHYs of two advertising reports");
  auto cut = std::vector<uint8_t>(report.begin(), report.begin() + 20);
  broadcom::correctEvent(cut);
}

// The controller's side of the rings, as its firmware has it.
struct FakeBroadcom {
  static constexpr uint64_t kAddress = 0x40000000;
  struct Ring {
    uint64_t address = 0;
    unsigned entries = 0;
    size_t size = 16;
    unsigned completion = 0;
    bool there = false;
  };

  template <typename T> T load(uint64_t address) const {
    T value;
    std::memcpy(&value, memory.data() + (address - kAddress), sizeof(value));
    return value;
  }
  void store(uint64_t address, std::span<const uint8_t> bytes) {
    std::memcpy(memory.data() + (address - kAddress), bytes.data(), bytes.size());
  }
  void storeIndex(uint64_t array, unsigned i, uint16_t value) {
    store(array + 2 * i, {reinterpret_cast<uint8_t *>(&value), 2});
  }

  void start(uint64_t context) {
    check((load<uint16_t>(context) == 1) && (load<uint16_t>(context + 2) == 0x68), "a context");
    completionHeads = load<uint64_t>(context + 16);
    transferTails = load<uint64_t>(context + 24);
    completionTails = load<uint64_t>(context + 32);
    transferHeads = load<uint64_t>(context + 40);
    completions[0] = {load<uint64_t>(context + 52), load<uint16_t>(context + 70), 16, 0, true};
    transfers[0] = {load<uint64_t>(context + 60), load<uint16_t>(context + 68),
                    16u + 4 * memory[context - kAddress + 81], 0, true};
  }

  // Puts an entry in the completion ring that answers `ring`.
  void complete(unsigned ring, uint16_t number, std::span<const uint8_t> bytes, uint8_t flags = 0) {
    auto &to = completions[transfers[ring].completion];
    auto at = transfers[ring].completion;
    auto head = load<uint16_t>(completionHeads + 2 * at);
    std::vector<uint8_t> entry(16);
    entry[0] = flags;
    entry[2] = static_cast<uint8_t>(ring);
    entry[4] = static_cast<uint8_t>(number);
    entry[5] = static_cast<uint8_t>(number >> 8);
    entry[6] = static_cast<uint8_t>(bytes.size());
    entry[7] = static_cast<uint8_t>(bytes.size() >> 8);
    if (!flags) {
      entry.insert(entry.end(), bytes.begin(), bytes.end());
    }
    store(to.address + head * to.size, entry);
    storeIndex(completionHeads, at, static_cast<uint16_t>((head + 1) % to.entries));
  }

  // Takes everything the host put in a ring, and says it did.
  std::vector<std::vector<uint8_t>> take(unsigned ring) {
    std::vector<std::vector<uint8_t>> packets;
    auto &from = transfers[ring];
    auto tail = load<uint16_t>(transferTails + 2 * ring);
    while (tail != load<uint16_t>(transferHeads + 2 * ring)) {
      auto entry = from.address + tail * from.size;
      auto length = load<uint16_t>(entry + 1);
      auto bytes = (load<uint8_t>(entry) & 1) ? load<uint64_t>(entry + 4) : entry + 16;
      auto start = memory.begin() + static_cast<ptrdiff_t>(bytes - kAddress);
      packets.emplace_back(start, start + length);
      tail = static_cast<uint16_t>((tail + 1) % from.entries);
      storeIndex(transferTails, ring, tail);
      complete(ring, load<uint16_t>(entry + 12), {});
      if (!ring) {
        make(packets.back());
      }
    }
    return packets;
  }

  void make(const std::vector<uint8_t> &message) {
    auto word = [&](size_t at) {
      return static_cast<unsigned>(message[at] | (message[at + 1] << 8));
    };
    uint64_t address = 0;
    std::memcpy(&address, message.data() + 8, sizeof(address));
    auto size = 16u + 4 * message[2];
    if (message[0] == 2) {
      completions[word(4)] = {address, word(16), size, 0, true};
    } else {
      check(completions[word(26)].there, "a ring whose completion ring is there");
      transfers[word(4)] = {address, word(24), size, word(26), true};
    }
  }

  // Sends the host data through the next buffer it gave.
  void sendData(const std::vector<uint8_t> &bytes) {
    auto tail = load<uint16_t>(transferTails + 2 * 6);
    check(tail != load<uint16_t>(transferHeads + 2 * 6), "a buffer to send data in");
    auto entry = transfers[6].address + tail * 16u;
    store(load<uint64_t>(entry + 4), bytes);
    complete(6, load<uint16_t>(entry + 12), bytes, 1);
    storeIndex(transferTails, 6, static_cast<uint16_t>((tail + 1) % transfers[6].entries));
  }

  std::vector<uint8_t> memory = std::vector<uint8_t>(broadcom::Rings::kSize, 0xee);
  uint64_t completionHeads = 0, transferTails = 0, completionTails = 0, transferHeads = 0;
  Ring completions[6];
  Ring transfers[9];
};

void testBroadcomRings() {
  using broadcom::Rings;
  using broadcom::Transfer;
  FakeBroadcom device;
  std::vector<std::pair<unsigned, unsigned>> bells;
  Rings rings(
      device.memory.data(), FakeBroadcom::kAddress,
      [&](uint16_t doorbell, uint16_t head) { bells.emplace_back(doorbell, head); },
      [] { std::atomic_thread_fence(std::memory_order_seq_cst); });

  std::vector<uint16_t> taken;
  std::vector<std::pair<Transfer, std::vector<uint8_t>>> received;
  auto poll = [&] {
    return rings.poll([&](Transfer, uint16_t number) { taken.push_back(number); },
                      [&](Transfer ring, std::span<const uint8_t> bytes) {
                        received.push_back({ring, {bytes.begin(), bytes.end()}});
                      });
  };

  // Twice, as when the controller is started again.
  for (int round = 0; round < 2; ++round) {
    rings.reset();
    device.start(rings.context());
    check(!rings.room(Transfer::kCommands), "no ring before it is made");
    for (unsigned step = 0; step < Rings::kSteps; ++step) {
      auto sent = rings.make(step);
      device.take(0);
      taken.clear();
      check(poll() && sent && (taken == std::vector{*sent}), "a ring made");
      rings.made(step);
    }
    auto there = [](const auto &ring) { return ring.there; };
    check(std::ranges::count_if(device.completions, there) == 5, "five completion rings");
    check(std::ranges::count_if(device.transfers, there) == 7, "seven transfer rings");
    check((device.transfers[2].address == 0) && (device.transfers[4].address == 0),
          "rings with nothing in memory");

    // Each ring to the controller, often enough to go around, with no room once it is full.
    for (auto ring : {Transfer::kCommands, Transfer::kVoiceOut, Transfer::kDataOut}) {
      auto longest = (ring == Transfer::kDataOut) ? Rings::kLongestData : Rings::kLongestEvent;
      check(!rings.send(ring, std::vector<uint8_t>(Rings::kLongestData + 1)), "a packet too long");
      for (int lap = 0; lap < 3; ++lap) {
        std::vector<std::vector<uint8_t>> sent;
        std::vector<uint16_t> numbers;
        bells.clear();
        while (rings.room(ring)) {
          std::vector<uint8_t> packet(longest - sent.size(), static_cast<uint8_t>(sent.size()));
          auto number = rings.send(ring, packet);
          check(number.has_value(), "a packet sent");
          numbers.push_back(number.value_or(0));
          sent.push_back(packet);
        }
        check(sent.size() == Rings::kEntries - 1, "a full ring");
        check(bells.size() == ((ring == Transfer::kVoiceOut) ? 0 : sent.size()), "doorbells");
        check(!rings.send(ring, sent[0]), "a packet there is no room for");
        check(device.take(static_cast<unsigned>(ring)) == sent, "what was sent is what came");
        taken.clear();
        check(poll() && (taken == numbers), "the packets taken");
      }
    }

    // Events in place, and data in the host's buffers or in place.
    received.clear();
    std::vector<std::pair<Transfer, std::vector<uint8_t>>> wanted;
    bells.clear();
    for (unsigned i = 0; i < 400; ++i) {
      std::vector<uint8_t> event(1 + i % Rings::kLongestEvent, static_cast<uint8_t>(i));
      device.complete(2, 0, event);
      wanted.push_back({Transfer::kEvents, event});
      std::vector<uint8_t> data(1 + i % Rings::kLongestData, static_cast<uint8_t>(i + 1));
      device.sendData(data);
      wanted.push_back({Transfer::kDataIn, data});
      check(poll(), "what came makes sense");
    }
    check(received == wanted, "what the controller sent");
    check((bells.size() == 800) && (bells[0] == std::pair{2u, 16u}) &&
              (bells[1] == std::pair{4u, 16u}),
          "room for one more each time");

    // What makes no sense is skipped: an answer to nothing, one from another time, and too much.
    device.complete(1, 0, {});
    check(!poll(), "an answer to nothing");
    device.complete(6, 0x7700, std::vector<uint8_t>(4), 1);
    check(!poll(), "data in a buffer of another time");
    received.clear();
    auto place = device.completions[2].address +
                 device.load<uint16_t>(device.completionHeads + 4) * device.completions[2].size;
    device.complete(2, 0, std::vector<uint8_t>(4));
    device.store(place + 6, bytesOf("\x2c\x01"));
    check(!poll() && received.empty(), "an event that is too long");
    device.storeIndex(device.completionHeads, 1, 999);
    check(!poll(), "a place past the ring's end");
  }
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
  testBroadcomSetup();
  testBroadcomRings();
  for (int i = 1; i < argc; ++i) {
    testInstalled(argv[i]);
  }
  return failures ? 1 : 0;
}
