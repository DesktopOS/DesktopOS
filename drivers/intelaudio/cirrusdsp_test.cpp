// Reads the CS35L56 firmware and tunings installed for the XPS 13 (firmware/cirrus), and checks
// what the driver takes from them, and from a calibration variable laid out as the laptop's.
#include "cirrusdsp.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <vector>

namespace {
using namespace desktop::intelaudio::halo;

void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "Cirrus DSP files: %s\n", message);
    exit(1);
  }
}

std::vector<uint8_t> load(const char *path) {
  std::ifstream file(path, std::ios::binary);
  check(file.good(), "a file could not be opened");
  return {std::istreambuf_iterator<char>(file), {}};
}

void be32(std::vector<uint8_t> &out, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8)
    out.push_back(static_cast<uint8_t>(value >> shift));
}

void le32(std::vector<uint8_t> &out, uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8)
    out.push_back(static_cast<uint8_t>(value >> shift));
}

// Whether every write lands within the memory its address is in, as the CS35L56 maps them.
bool inMemories(const std::vector<Write> &writes) {
  struct Range {
    uint32_t first, end;
  };
  constexpr Range kMemories[] = {
      {0x2000000, 0x2006000}, // XM packed
      {0x2800000, 0x2808000}, // XM, 24-bit
      {0x2c00000, 0x2c047f4}, // YM packed
      {0x3400000, 0x3405ff8}, // YM, 24-bit
      {0x3800000, 0x3804fec}, // PM packed
  };
  for (const auto &write : writes) {
    bool inside = false;
    for (auto range : kMemories)
      inside |= write.address >= range.first && write.address + write.bytes.size() <= range.end;
    if (!inside)
      return false;
  }
  return true;
}
} // namespace

int main(int argc, char **argv) {
  check(argc == 8, "expected the firmware and six tunings");
  auto file = load(argv[1]);
  Firmware firmware;
  check(!parseFirmware(file, firmware), "the firmware was refused");
  // Linux logged this timestamp loading the file on the laptop.
  check(firmware.timestamp == 0x68d1a788, "the firmware's timestamp");
  check(!firmware.writes.empty() && inMemories(firmware.writes),
        "the firmware writes outside the DSP's memories");

  // The algorithms the driver addresses controls of: the calibration's, in YM, and the tuning's
  // identification, in XM.
  constexpr uint32_t kCalibration = 0x9f210, kIdentity = 0x9f212;
  std::set<uint32_t> ids;
  for (const auto &each : firmware.coefficients)
    ids.insert(each.algorithm);
  check(ids.contains(kCalibration) && ids.contains(kIdentity),
        "the firmware lacks the calibration or identity algorithm");
  // And those the tunings have blocks for, found by walking their blocks apart from the parser:
  // 20-byte headers with the algorithm at 4 and the length at 16, each block padded to four bytes.
  // The DSP lists 42 algorithms besides the firmware's own, as Linux logged on the laptop.
  constexpr uint32_t kFirmwareId = 0x1a01d6;
  for (int index = 2; index < 8; ++index) {
    auto bin = load(argv[index]);
    for (size_t at = bin[4]; at + 20 <= bin.size();) {
      uint32_t id =
          bin[at + 4] | bin[at + 5] << 8 | bin[at + 6] << 16 | uint32_t(bin[at + 7]) << 24;
      if (id && id != kFirmwareId)
        ids.insert(id);
      at += (20 + (bin[at + 16] | bin[at + 17] << 8 | bin[at + 18] << 16) + 3) & ~size_t{3};
    }
  }
  check(ids.size() <= 42, "the files name more algorithms than the DSP has");

  // An algorithm list as the DSP gives it: the firmware's own entry, then each algorithm with
  // bases that set its controls apart, kSpan words each, and the terminator.
  constexpr uint32_t kSpan = 0x400;
  std::vector<uint8_t> header;
  for (uint32_t word : {0x40000u, 1u, 2u, kFirmwareId, 0x40509u, 0u, kSpan, 0u, kSpan})
    be32(header, word);
  be32(header, static_cast<uint32_t>(ids.size()));
  std::vector<uint8_t> list;
  uint32_t base = kSpan;
  for (auto id : ids) {
    for (uint32_t word : {id, 0x40509u, base, kSpan, base, kSpan})
      be32(list, word);
    base += kSpan;
  }
  be32(list, kListEnd);
  Algorithms algorithms;
  uint32_t count = 0;
  check(!parseHeader(header, algorithms, count) && count == ids.size(), "the list's header");
  check(algorithms.list.front().id == kFirmwareId && algorithms.vendor == 2,
        "the firmware's own entry");
  check(!parseList(list, count, algorithms) && algorithms.list.size() == ids.size() + 1,
        "the algorithm list");
  list[count * kAlgorithmBytes] ^= 1;
  Algorithms broken = algorithms;
  check(parseList(list, count, broken) != nullptr, "a list without its terminator was taken");

  // Each calibration control is a word in YM at the algorithm's base plus its offset.
  auto *calibration = algorithms.find(kCalibration);
  for (const char *name : {"CAL_R", "CAL_AMBIENT", "CAL_STATUS", "CAL_CHECKSUM"}) {
    auto at = controlAddress(firmware, algorithms, kCalibration, kYm, name);
    check(at >= 0x3400000 + calibration->ym * 4 && at < 0x3400000 + (calibration->ym + kSpan) * 4,
          "a calibration control is not in its algorithm's YM");
  }
  check(controlAddress(firmware, algorithms, kIdentity, kXm, "AS_PRJCT_ID") != 0,
        "the tuning's project ID control");
  check(controlAddress(firmware, algorithms, kCalibration, kYm, "NO_SUCH_CONTROL") == 0,
        "a control the firmware lacks was found");

  // Each tuning is version 4.5.9, as the firmware is, and places every block it writes in an
  // algorithm the firmware has.
  for (int index = 2; index < 8; ++index) {
    auto bin = load(argv[index]);
    Tuning tuning;
    check(!parseTuning(bin, algorithms, tuning), "a tuning was refused");
    check(tuning.version == 0x040509, "a tuning's version");
    check(!tuning.writes.empty() && !tuning.unplaced, "a tuning has blocks with no place");
    for (const auto &write : tuning.writes) {
      bool placed = false;
      for (const auto &each : algorithms.list)
        placed |= (write.address >= 0x2800000 + each.xm * 4 &&
                   write.address < 0x2800000 + (each.xm + kSpan) * 4) ||
                  (write.address >= 0x3400000 + each.ym * 4 &&
                   write.address < 0x3400000 + (each.ym + kSpan) * 4) ||
                  (write.address >= ((0x2000000 + each.xm * 3) & ~3u) &&
                   write.address < 0x2000000 + (each.xm + kSpan) * 3) ||
                  (write.address >= ((0x2c00000 + each.ym * 3) & ~3u) &&
                   write.address < 0x2c00000 + (each.ym + kSpan) * 3);
      check(placed, "a tuning writes outside its algorithm's data");
    }
  }
  Tuning truncated;
  check(parseTuning(std::span(file).first(64), algorithms, truncated) != nullptr,
        "a firmware file was taken for a tuning");
  Firmware cut;
  check(parseFirmware(std::span(file).first(file.size() - 3), cut) != nullptr,
        "a truncated firmware was taken");

  // The unique ID packs the OTP's lot, X, Y, wafer and DVS bytes.
  const uint8_t otp[12] = {0x11, 0x22, 0, 0, 0x33, 0x44, 0x55, 0x66, 0, 0, 0, 0x77};
  check(siliconId(std::span<const uint8_t, 12>(otp)) == 0x0000334455'77226611ull, "the silicon ID");

  // A calibration variable as the XPS 13's: eight entries, the first two the amplifiers'.
  std::vector<uint8_t> variable;
  le32(variable, 8 + 8 * 20);
  le32(variable, 8);
  auto entry = [&](uint64_t target, uint32_t time, int8_t ambient, uint16_t resistance) {
    le32(variable, static_cast<uint32_t>(target));
    le32(variable, static_cast<uint32_t>(target >> 32));
    le32(variable, time);
    le32(variable, 0);
    variable.push_back(static_cast<uint8_t>(ambient));
    variable.push_back(1);
    variable.push_back(static_cast<uint8_t>(resistance));
    variable.push_back(static_cast<uint8_t>(resistance >> 8));
  };
  entry(0x0001000200030004ull, 100, 30, 0x0dd2);
  entry(0x0001000200030005ull, 100, 29, 0x0e3d);
  entry(0, 0, 0, 0);
  entry(0, 100, -5, 0x0abc);
  for (int index = 4; index < 8; ++index)
    entry(0, 0, 0, 0);
  Calibration found;
  check(!findCalibration(variable, 0x0001000200030005ull, 0, found) && found.resistance == 0x0e3d &&
            found.ambient == 29 && found.status == 1,
        "the right amplifier's entry");
  check(!findCalibration(variable, 0x0001000200030006ull, 3, found) && found.resistance == 0x0abc &&
            found.ambient == -5,
        "an entry naming no amplifier at the amplifier's index");
  check(findCalibration(variable, 0x0001000200030006ull, 1, found) != nullptr,
        "another amplifier's entry was taken at the index");
  check(findCalibration(variable, 0x0001000200030006ull, 2, found) != nullptr,
        "an entry never calibrated was taken");
  variable.resize(variable.size() - 1);
  check(findCalibration(variable, 0x0001000200030004ull, 0, found) != nullptr,
        "a variable shorter than its count was taken");
  return 0;
}
