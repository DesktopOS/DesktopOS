/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cirrus Logic HALO DSP firmware, tunings and calibration
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The files Cirrus Logic distributes for its amplifiers' HALO DSP, read as the CS35L56 takes them:
// the firmware (.wmfw), a tuning for it (.bin), and the factory calibration a laptop's firmware
// keeps in a UEFI variable. Each parser checks its file's structure and returns null, or why it
// refused the file. See drivers/intelaudio/README.md#the-amplifiers.
namespace desktop::intelaudio::halo {

// The DSP's memories as the files name them. The 24-bit memories hold a DSP word in each 32-bit
// register; the packed ones four words in three registers, and program memory one 40-bit
// instruction in five bytes.
enum Memory : uint16_t {
  kXm = 5,
  kYm = 6,
  kPmPacked = 0x10,
  kXmPacked = 0x11,
  kYmPacked = 0x12,
};

// The register where DSP word `offset` of `memory` is, on a CS35L56, or 0 for a memory it has not.
uint32_t address(uint16_t memory, uint32_t offset);

// Bytes to write at a register, in the order the device takes them: big-endian 32-bit values.
struct Write {
  uint32_t address = 0;
  std::span<const uint8_t> bytes;
};

// A control the firmware describes: a value of `length` bytes at `offset` words from the base its
// algorithm has in `memory`.
struct Coefficient {
  uint32_t algorithm = 0;
  uint16_t memory = 0;
  uint32_t offset = 0;
  std::string name;
  uint32_t length = 0;
  uint16_t flags = 0;
};

// A HALO firmware file, format 3: what it writes into the DSP's memories, and the controls its
// algorithms have. The writes refer into the file.
struct Firmware {
  std::vector<Write> writes;
  std::vector<Coefficient> coefficients;
  uint64_t timestamp = 0;
};
const char *parseFirmware(std::span<const uint8_t> file, Firmware &firmware);

// The firmware and its algorithms as the DSP lists them once the firmware is in memory: each
// algorithm's version and where its data starts in XM and in YM, in DSP words. The first entry is
// the firmware's own.
struct Algorithm {
  uint32_t id = 0, version = 0, xm = 0, ym = 0;
};
struct Algorithms {
  uint32_t vendor = 0;
  std::vector<Algorithm> list;
  const Algorithm *find(uint32_t id) const;
  // The register where the data of `algorithm` starts in `memory`, or 0 if either is unknown.
  uint32_t base(uint32_t algorithm, uint16_t memory) const;
};

// The list's header is kHeaderBytes at the start of XM; it gives how many algorithms follow, each
// kAlgorithmBytes, and then a terminator word.
constexpr size_t kHeaderBytes = 40, kAlgorithmBytes = 24;
constexpr uint32_t kListEnd = 0xbedead;
const char *parseHeader(std::span<const uint8_t> header, Algorithms &algorithms, uint32_t &count);
const char *parseList(std::span<const uint8_t> list, uint32_t count, Algorithms &algorithms);

// The register `name`, a control of `algorithm` in `memory`, is at, or 0.
uint32_t controlAddress(const Firmware &firmware, const Algorithms &algorithms, uint32_t algorithm,
                        uint16_t memory, std::string_view name);

// A tuning for the firmware, as its .bin gives it: the writes it makes, at the algorithms' bases.
// A block for an algorithm the firmware does not list is counted in `unplaced` and skipped.
struct Tuning {
  uint32_t version = 0;
  std::vector<Write> writes;
  unsigned unplaced = 0;
};
const char *parseTuning(std::span<const uint8_t> file, const Algorithms &algorithms,
                        Tuning &tuning);

// An amplifier's factory calibration: its silicon's unique ID, the ambient temperature in degrees
// Celsius, the calibration's status and the speaker's measured resistance.
struct Calibration {
  uint64_t target = 0;
  int8_t ambient = 0;
  uint8_t status = 0;
  uint16_t resistance = 0;
};

// The unique ID an amplifier's OTP gives, from the 12 bytes from OTP_MEM_53 as the device sends
// them.
uint64_t siliconId(std::span<const uint8_t, 12> otp);

// The entry of CirrusSmartAmpCalibrationData (vendor 02f9af02-7734-4233-b43d-93fe5aa35db3) for the
// amplifier with silicon ID `target`, or failing one, entry `index` if it names no amplifier.
// Entries never calibrated are passed over.
const char *findCalibration(std::span<const uint8_t> variable, uint64_t target, unsigned index,
                            Calibration &calibration);
} // namespace desktop::intelaudio::halo
