/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   CDC NCM transfer blocks
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// The 16-bit NCM Transfer Blocks of CDC NCM 1.0 (section 3): how an NCM adapter packs Ethernet
// frames into one bulk transfer each way. A block is a 12-byte header (NTH16), datagram pointer
// tables (NDP16) chained from it, and the frames they point at. Pure layout, tested on the build
// machine; drivers/ethernet.md#usb-adapters says how UsbEthernet uses it.
namespace desktop::usb_ethernet {
constexpr size_t kNtbHeaderSize = 12;
constexpr size_t kEthernetHeaderSize = 14;

// GET_NTB_PARAMETERS's answer (NCM 1.0, 6.2.1), 28 bytes, after Linux's checks of the alignment
// fields (cdc_ncm_set_dgram_size and cdc_ncm_setup): a divisor or table alignment that is not a
// power of two of at least four, or not below the block size, becomes four, and a remainder not
// below its divisor becomes zero.
struct NtbParameters {
  uint16_t formats = 0;
  uint32_t inMaxSize = 0;
  uint16_t inDivisor = 0;
  uint16_t inRemainder = 0;
  uint16_t inAlignment = 0;
  uint32_t outMaxSize = 0;
  uint16_t outDivisor = 4;
  uint16_t outRemainder = 0;
  uint16_t outAlignment = 4;

  // Zero for no limit, as the NCM errata has it.
  uint16_t outMaxDatagrams = 0;

  bool supportsNtb32() const { return (formats & 2) != 0; }
};

// False if fewer than 28 bytes arrived, or the device supports no 16-bit blocks.
bool parseNtbParameters(const uint8_t *bytes, size_t size, NtbParameters &out);

// Where one datagram is within a received block.
struct Datagram {
  uint32_t offset = 0;
  uint32_t length = 0;
};

// Walks a received NTB16's tables into `datagrams`, which is cleared first. A datagram outside the
// block, or shorter than an Ethernet header, is skipped. False, with what was found before it kept,
// for a malformed block: a header or table that is not where it says, has the wrong signature, or a
// chain of more than eight tables, which only a looping one makes.
bool parseNtb16(const uint8_t *bytes, size_t size, std::vector<Datagram> &datagrams);

// Lays out one NTB16 for sending: the header, then one table with room for every datagram the block
// may hold, then the datagrams, each placed so that its payload after the Ethernet header is
// aligned as the device asked. `capacity` is the most the block may be, at most outMaxSize.
class Ntb16Writer {
public:
  Ntb16Writer(const NtbParameters &parameters, size_t capacity, size_t maximumDatagrams);

  // Starts an empty block.
  void reset();

  // Whether a datagram of `length` bytes fits after those added.
  bool fits(size_t length) const;

  // Adds a datagram of `length` bytes, which must fit, and returns its offset in the block.
  size_t add(size_t length);

  size_t count() const { return lengths_.size(); }

  // Writes the header and table into `block`, which holds the datagrams at the offsets `add`
  // returned, zeroes the padding, and returns the block's length. A block whose length is a whole
  // number of `maxPacket` packets and below `capacity` gets one more zero byte, so that it ends in
  // a short packet, as Linux's cdc_ncm_fill_tx_frame does; the header's length includes it.
  size_t finish(uint8_t *block, uint16_t sequence, uint16_t maxPacket) const;

private:
  size_t aligned(size_t at) const;

  size_t capacity_;
  size_t maximumDatagrams_;
  size_t tableOffset_;
  size_t tableLength_;
  size_t firstDatagram_;
  size_t modulus_;
  size_t remainder_;
  size_t end_;
  std::vector<uint32_t> offsets_;
  std::vector<uint32_t> lengths_;
};
} // namespace desktop::usb_ethernet
