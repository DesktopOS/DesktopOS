/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Bluetooth firmware files
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace desktop::bluetooth::intel {
// How an Intel bootloader takes an .sfi file (intel.cpp): as Secure Send fragments, each a type and
// a run of the file. Kept apart from the transport, so the build machine tests it.
struct Fragment {
  uint8_t type = 0;
  size_t offset = 0;
  size_t length = 0;

  bool operator==(const Fragment &) const = default;
};

struct Plan {
  std::vector<Fragment> fragments;

  // Where Intel Reset boots the firmware, from the file's Write Boot Params command, and the
  // firmware's build, week and year from the same command.
  uint32_t bootAddress = 0;
  uint8_t build = 0;
  uint8_t week = 0;
  uint8_t year = 0;
};

// Which signed header the bootloader checks. Files for hardware variants up to 0x14 have an RSA
// header alone, with the commands after it. Later files have an ECDSA header after the RSA one, the
// commands after both, and the bootloader checks the header its secure boot engine takes: RSA for
// engine type 0, ECDSA for 1 (Read Version's SBE type).
enum class Signature { kRsa, kRsaOfBoth, kEcdsaOfBoth };

// The RSA header: a 128-byte CSS header, a 256-byte public key and a 256-byte signature, with four
// bytes between the key and the signature that are not sent. The ECDSA header after it: a 128-byte
// CSS header, a 96-byte public key and a 96-byte signature. Each part goes as fragments of its own
// type, split at kLongestFragment as Linux's btintel splits them; FreeBSD's iwmbtfw sends the RSA
// key and signature in halves instead.
inline constexpr size_t kRsaHeader = 644;
inline constexpr size_t kCssVersionAt = 8;
inline constexpr uint32_t kCssVersionRsa = 0x00010000;
inline constexpr uint32_t kCssVersionEcdsa = 0x00020000;
inline constexpr size_t kCssHeader = 0x80;
inline constexpr size_t kPublicKey = 0x100;
inline constexpr size_t kSignatureAt = 0x184;
inline constexpr size_t kSignature = 0x100;
inline constexpr size_t kEcdsaHeader = 320;
inline constexpr uint8_t kEcdsaHeaderType = 0x06;
inline constexpr size_t kEcdsaPublicKey = 96;
inline constexpr size_t kEcdsaSignature = 96;
inline constexpr uint8_t kFragmentCss = 0x00;
inline constexpr uint8_t kFragmentData = 0x01;
inline constexpr uint8_t kFragmentSignature = 0x02;
inline constexpr uint8_t kFragmentPublicKey = 0x03;

// Secure Send carries at most 252 bytes of the file a command.
inline constexpr size_t kLongestFragment = 252;

inline constexpr uint16_t kWriteBootParams = 0xfc0e;

inline uint32_t little32(const uint8_t *bytes) {
  return bytes[0] | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) |
         (uint32_t{bytes[3]} << 24);
}

// The fragments for an .sfi file: the header `signature` names, then the firmware's commands in
// runs whose length is a multiple of four, as Secure Send requires, split at kLongestFragment. The
// file pads with no-op commands so that runs line up. Nothing for a file without the headers
// `signature` needs, one that ends partway through a command or a run, or one without Write Boot
// Params.
inline std::optional<Plan> plan(const std::vector<uint8_t> &file,
                                Signature signature = Signature::kRsa) {
  if ((file.size() < kRsaHeader) || (little32(file.data() + kCssVersionAt) != kCssVersionRsa)) {
    return std::nullopt;
  }
  auto both = signature != Signature::kRsa;
  if (both &&
      ((file.size() < kRsaHeader + kEcdsaHeader) || (file[kRsaHeader] != kEcdsaHeaderType) ||
       (little32(file.data() + kRsaHeader + kCssVersionAt) != kCssVersionEcdsa))) {
    return std::nullopt;
  }
  Plan made;
  auto send = [&](uint8_t type, size_t offset, size_t length) {
    while (length) {
      auto fragment = length < kLongestFragment ? length : kLongestFragment;
      made.fragments.push_back({type, offset, fragment});
      offset += fragment;
      length -= fragment;
    }
  };
  if (signature == Signature::kEcdsaOfBoth) {
    send(kFragmentCss, kRsaHeader, kCssHeader);
    send(kFragmentPublicKey, kRsaHeader + kCssHeader, kEcdsaPublicKey);
    send(kFragmentSignature, kRsaHeader + kCssHeader + kEcdsaPublicKey, kEcdsaSignature);
  } else {
    send(kFragmentCss, 0, kCssHeader);
    send(kFragmentPublicKey, kCssHeader, kPublicKey);
    send(kFragmentSignature, kSignatureAt, kSignature);
  }

  bool booted = false;
  size_t at = both ? kRsaHeader + kEcdsaHeader : kRsaHeader;
  size_t run = 0;
  while (at + run + 3 <= file.size()) {
    const auto *command = file.data() + at + run;
    auto opcode = static_cast<uint16_t>(command[0] | (command[1] << 8));
    size_t length = command[2];
    if (at + run + 3 + length > file.size()) {
      return std::nullopt;
    }
    if ((opcode == kWriteBootParams) && (length >= 7)) {
      made.bootAddress = little32(command + 3);
      made.build = command[7];
      made.week = command[8];
      made.year = command[9];
      booted = true;
    }
    run += 3 + length;
    if (!(run % 4)) {
      send(kFragmentData, at, run);
      at += run;
      run = 0;
    }
  }
  if ((at != file.size()) || !booted) {
    return std::nullopt;
  }
  return made;
}

// A device configuration (.ddc) file's records, each a length byte and that many bytes after it,
// as the offset and size of each with its length byte. Nothing for a file that ends partway
// through a record, or has one Linux would refuse: shorter than 3 bytes or longer than 255.
struct Record {
  size_t offset = 0;
  size_t length = 0;
};

inline std::optional<std::vector<Record>> records(const std::vector<uint8_t> &ddc) {
  std::vector<Record> found;
  size_t at = 0;
  while (at < ddc.size()) {
    size_t length = size_t{ddc[at]} + 1;
    if ((length < 3) || (length > 255) || (at + length > ddc.size())) {
      return std::nullopt;
    }
    found.push_back({at, length});
    at += length;
  }
  return found;
}

// What a controller answers Read Version with when asked in its TLV form (parameter 0xff), as the
// integrated controllers from BlazarI on answer it: a run of type, length and value, of which these
// are the ones the loader uses. Types and minimum lengths follow Linux's btintel.
struct Version {
  uint32_t cnviTop = 0;
  uint32_t cnvrTop = 0;
  uint32_t cnviBt = 0;
  uint8_t imageType = 0;
  uint16_t timestamp = 0;
  uint8_t buildType = 0;
  uint32_t buildNumber = 0;
  uint8_t secureBoot = 0;
  uint8_t otpLock = 0;
  uint8_t apiLock = 0;
  uint8_t debugLock = 0;
  uint8_t minimumBuild = 0;
  uint8_t minimumWeek = 0;
  uint8_t minimumYear = 0;
  uint8_t limitedCce = 0;
  uint8_t sbeType = 0;
  uint32_t sha1 = 0;
  std::string firmwareId;

  uint8_t platform() const { return static_cast<uint8_t>(cnviBt >> 8); }
  uint8_t variant() const { return static_cast<uint8_t>((cnviBt >> 16) & 0x3f); }
};

inline constexpr uint8_t kImageBootloader = 0x01;
inline constexpr uint8_t kImageIntermediate = 0x02;
inline constexpr uint8_t kImageOperational = 0x03;

// The return parameters after the status. Nothing if a value is shorter than its type needs or runs
// past the end.
inline std::optional<Version> parseVersion(const uint8_t *bytes, size_t length) {
  Version version;
  size_t at = 0;
  while (at < length) {
    if (at + 2 > length) {
      return std::nullopt;
    }
    auto type = bytes[at];
    size_t size = bytes[at + 1];
    const auto *value = bytes + at + 2;
    if (at + 2 + size > length) {
      return std::nullopt;
    }
    size_t needed = 0;
    switch (type) {
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x1f:
    case 0x32:
      needed = 4;
      break;
    case 0x1d:
      needed = 2;
      break;
    case 0x1c:
    case 0x1e:
    case 0x28:
    case 0x2a:
    case 0x2b:
    case 0x2c:
    case 0x2e:
    case 0x2f:
      needed = 1;
      break;
    case 0x2d:
      needed = 3;
      break;
    default:
      break;
    }
    if (size < needed) {
      return std::nullopt;
    }
    switch (type) {
    case 0x10:
      version.cnviTop = little32(value);
      break;
    case 0x11:
      version.cnvrTop = little32(value);
      break;
    case 0x12:
      version.cnviBt = little32(value);
      break;
    case 0x1c:
      version.imageType = value[0];
      break;
    case 0x1d:
      version.timestamp = static_cast<uint16_t>(value[0] | (value[1] << 8));
      break;
    case 0x1e:
      version.buildType = value[0];
      break;
    case 0x1f:
      version.buildNumber = little32(value);
      break;
    case 0x28:
      version.secureBoot = value[0];
      break;
    case 0x2a:
      version.otpLock = value[0];
      break;
    case 0x2b:
      version.apiLock = value[0];
      break;
    case 0x2c:
      version.debugLock = value[0];
      break;
    case 0x2d:
      version.minimumBuild = value[0];
      version.minimumWeek = value[1];
      version.minimumYear = value[2];
      break;
    case 0x2e:
      version.limitedCce = value[0];
      break;
    case 0x2f:
      version.sbeType = value[0];
      break;
    case 0x32:
      version.sha1 = little32(value);
      break;
    case 0x50: {
      // Text, possibly ending in a zero.
      size_t end = 0;
      while ((end < size) && value[end]) {
        ++end;
      }
      version.firmwareId.assign(reinterpret_cast<const char *>(value), end);
      break;
    }
    default:
      break;
    }
    at += 2 + size;
  }
  return version;
}

// A CNVi or CNVr's type and step as a file name has them: (type << 4 | step), its bytes swapped.
inline uint16_t packedTop(uint32_t top) {
  auto packed = static_cast<uint16_t>(((top & 0xfff) << 4) | ((top >> 24) & 0xf));
  return static_cast<uint16_t>((packed >> 8) | (packed << 8));
}

// The file a controller answering `version` loads next, with `suffix` (sfi or ddc), as Linux names
// it: from BlazarI (hardware variant 0x1e) on, a bootloader takes the intermediate loader
// (ibt-<cnvi>-<cnvr>-iml), which names the operational firmware by its firmware ID
// (ibt-<cnvi>-<cnvr>-<id>); otherwise ibt-<cnvi>-<cnvr>.
inline std::string firmwareName(const Version &version, const char *suffix) {
  char name[96];
  auto cnvi = packedTop(version.cnviTop);
  auto cnvr = packedTop(version.cnvrTop);
  if ((version.variant() >= 0x1e) && (version.imageType == kImageBootloader)) {
    snprintf(name, sizeof(name), "ibt-%04x-%04x-iml.%s", cnvi, cnvr, suffix);
  } else if ((version.variant() >= 0x1e) && !version.firmwareId.empty()) {
    snprintf(name, sizeof(name), "ibt-%04x-%04x-%s.%s", cnvi, cnvr, version.firmwareId.c_str(),
             suffix);
  } else {
    snprintf(name, sizeof(name), "ibt-%04x-%04x.%s", cnvi, cnvr, suffix);
  }
  return name;
}
} // namespace desktop::bluetooth::intel
