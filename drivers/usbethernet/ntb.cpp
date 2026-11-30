/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   CDC NCM transfer blocks
 *   Desktop Drivers
 **********************************************************/
#include "ntb.h"

#include <algorithm>
#include <cstring>

namespace desktop::usb_ethernet {
namespace {
// "NCMH" and "NCM0", little-endian: a 16-bit block's header and a table whose datagrams carry no
// CRC, the only kind UsbEthernet asks for.
constexpr uint32_t kHeaderSignature = 0x484d434e;
constexpr uint32_t kTableSignature = 0x304d434e;

// A table's own fields, and each entry: offset and length.
constexpr size_t kTableHeaderSize = 8;
constexpr size_t kTableEntrySize = 4;

// The shortest table: its fields, one datagram and the terminating entry (NCM 1.0, 3.3.1).
constexpr size_t kTableMinimum = 16;

// Tables chained from one header. A device has no reason for more than one or two; a chain longer
// than this loops.
constexpr unsigned kMaximumTables = 8;

uint16_t read16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }

uint32_t read32(const uint8_t *at) {
  return uint32_t{at[0]} | (uint32_t{at[1]} << 8) | (uint32_t{at[2]} << 16) |
         (uint32_t{at[3]} << 24);
}

void write16(uint8_t *at, size_t value) {
  at[0] = static_cast<uint8_t>(value);
  at[1] = static_cast<uint8_t>(value >> 8);
}

void write32(uint8_t *at, uint32_t value) {
  write16(at, value & 0xffff);
  write16(at + 2, value >> 16);
}

// What Linux accepts for an alignment field: a power of two of at least four.
uint16_t checkedAlignment(uint16_t value) {
  return ((value >= 4) && !(value & (value - 1))) ? value : 4;
}
} // namespace

bool parseNtbParameters(const uint8_t *bytes, size_t size, NtbParameters &out) {
  if (size < 28) {
    return false;
  }
  out.formats = read16(bytes + 2);
  out.inMaxSize = read32(bytes + 4);
  out.inDivisor = read16(bytes + 8);
  out.inRemainder = read16(bytes + 10);
  out.inAlignment = read16(bytes + 12);
  out.outMaxSize = read32(bytes + 16);
  out.outDivisor = checkedAlignment(read16(bytes + 20));
  out.outRemainder = read16(bytes + 22);
  out.outAlignment = checkedAlignment(read16(bytes + 24));
  out.outMaxDatagrams = read16(bytes + 26);
  if (out.outRemainder >= out.outDivisor) {
    out.outRemainder = 0;
  }
  return (out.formats & 1) != 0;
}

bool parseNtb16(const uint8_t *bytes, size_t size, std::vector<Datagram> &datagrams) {
  datagrams.clear();
  if ((size < kNtbHeaderSize) || (read32(bytes) != kHeaderSignature) ||
      (read16(bytes + 4) != kNtbHeaderSize)) {
    return false;
  }

  size_t table = read16(bytes + 10);
  for (unsigned tables = 0; table; ++tables) {
    if ((tables == kMaximumTables) || (table < kNtbHeaderSize) ||
        (table + kTableHeaderSize > size) || (read32(bytes + table) != kTableSignature)) {
      return false;
    }
    size_t length = read16(bytes + table + 4);
    if ((length < kTableMinimum) || (table + length > size)) {
      return false;
    }

    // The last entry terminates the list, so it is not read as a datagram.
    auto entries = (length - kTableHeaderSize) / kTableEntrySize - 1;
    for (size_t entry = 0; entry < entries; ++entry) {
      auto *at = bytes + table + kTableHeaderSize + entry * kTableEntrySize;
      uint32_t offset = read16(at);
      uint32_t datagram = read16(at + 2);
      if (!offset || !datagram) {
        break;
      }
      if ((offset > size) || (datagram > size - offset) || (datagram < kEthernetHeaderSize)) {
        continue;
      }
      datagrams.push_back({offset, datagram});
    }
    table = read16(bytes + table + 6);
  }
  return true;
}

Ntb16Writer::Ntb16Writer(const NtbParameters &parameters, size_t capacity, size_t maximumDatagrams)
    : capacity_(std::min<size_t>(capacity, 0xffff)), maximumDatagrams_(maximumDatagrams) {
  auto alignment = std::max<size_t>(parameters.outAlignment, 4);
  tableOffset_ = (kNtbHeaderSize + alignment - 1) / alignment * alignment;
  tableLength_ = kTableHeaderSize + kTableEntrySize * (maximumDatagrams_ + 1);
  firstDatagram_ = tableOffset_ + tableLength_;

  // The remainder applies to the payload after the Ethernet header, so a datagram starts that much
  // earlier (Linux's cdc_ncm_setup).
  modulus_ = std::max<size_t>(parameters.outDivisor, 4);
  remainder_ = (parameters.outRemainder + modulus_ * 4 - kEthernetHeaderSize) & (modulus_ - 1);
  reset();
}

void Ntb16Writer::reset() {
  end_ = firstDatagram_;
  offsets_.clear();
  lengths_.clear();
}

size_t Ntb16Writer::aligned(size_t at) const {
  return at + (remainder_ + modulus_ - at % modulus_) % modulus_;
}

bool Ntb16Writer::fits(size_t length) const {
  return (lengths_.size() < maximumDatagrams_) && (aligned(end_) + length <= capacity_);
}

size_t Ntb16Writer::add(size_t length) {
  auto offset = aligned(end_);
  offsets_.push_back(static_cast<uint32_t>(offset));
  lengths_.push_back(static_cast<uint32_t>(length));
  end_ = offset + length;
  return offset;
}

size_t Ntb16Writer::finish(uint8_t *block, uint16_t sequence, uint16_t maxPacket) const {
  memset(block, 0, firstDatagram_);
  auto at = firstDatagram_;
  for (size_t i = 0; i < offsets_.size(); ++i) {
    memset(block + at, 0, offsets_[i] - at);
    at = offsets_[i] + lengths_[i];
  }

  auto length = end_;
  if (maxPacket && !(length % maxPacket) && (length < capacity_)) {
    block[length++] = 0;
  }

  write32(block, kHeaderSignature);
  write16(block + 4, kNtbHeaderSize);
  write16(block + 6, sequence);
  write16(block + 8, length);
  write16(block + 10, tableOffset_);

  auto *table = block + tableOffset_;
  write32(table, kTableSignature);
  write16(table + 4, tableLength_);
  write16(table + 6, 0);
  for (size_t i = 0; i < offsets_.size(); ++i) {
    write16(table + kTableHeaderSize + i * kTableEntrySize, offsets_[i]);
    write16(table + kTableHeaderSize + i * kTableEntrySize + 2, lengths_[i]);
  }
  return length;
}
} // namespace desktop::usb_ethernet
