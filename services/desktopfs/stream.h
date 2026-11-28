/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs streams
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "desktopfs.h"

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// What a snapshot sent from one desktopfs volume to another is made of, which DesktopFormat::send
// writes and DesktopFormat::receive reads, byte for byte, with nothing of either volume's layout in
// it: object numbers, headers and block contents in the clear, each block with the check the
// receiver records. See services/storage.md#sending-and-receiving.
//
// A stream is records, each its kind and its length in bytes, four bytes each, then what the kind
// holds, padded to a multiple of eight. Everything is little-endian. The first record begins the
// stream and the last ends it, with a SHA-256 over every byte before it.
namespace desktop::filesystem::desktopfs {

constexpr char kStreamMagic[8] = {'D', 'T', 'O', 'P', 'S', 'E', 'N', 'D'};
constexpr uint32_t kStreamVersion = 1;

constexpr size_t kStreamRecordHeader = 8;

// The kinds of record:
//
// - kStreamBegin: which snapshot of which volume the stream holds, and the snapshot it starts from,
//   with zeros for a full stream, which starts from nothing.
// - kStreamObject: an object, whose blocks and holes follow it: all of it, or only what changed
//   since the snapshot the stream starts from (StreamObject::how).
// - kStreamBlock: one block of the object before it, at an index, as stored.
// - kStreamHoles: a run of the object's blocks that are holes.
// - kStreamRemove: the object with a number, which the stream's snapshot does not have.
// - kStreamEnd: how many records came before it, and their digest.
constexpr uint32_t kStreamBegin = 1;
constexpr uint32_t kStreamObject = 2;
constexpr uint32_t kStreamBlock = 3;
constexpr uint32_t kStreamHoles = 4;
constexpr uint32_t kStreamRemove = 5;
constexpr uint32_t kStreamEnd = 6;

// The longest record, a block's.
constexpr size_t kStreamLongest = kStreamRecordHeader + 32 + kBlockSize;

struct StreamBegin {
  // The volume sent from, and the snapshot it holds, with its generation there, when it was taken,
  // in nanoseconds since the epoch, and its name.
  uint8_t volume[kUuidSize] = {};
  uint8_t snapshot[kUuidSize] = {};
  uint64_t generation = 0;
  uint64_t time = 0;
  std::string name;

  // The snapshot it starts from: zeros for a full stream.
  uint8_t from[kUuidSize] = {};

  bool full() const;
};

// How an object differs from what the snapshot a stream starts from has at its number, which its
// records say all of, or only what changed:
//
// - kStreamChanged: the same object, changed. Its blocks and holes are those of its tree's nodes
//   written since, each block it has past its new length gone.
// - kStreamContents: the same object, its bytes all replaced, as an exchange or a clone gives it
//   another file's. Every block it has is one of its records, and the rest are holes.
// - kStreamNew: another object, which replaces whatever has the number. As kStreamContents.
constexpr uint16_t kStreamChanged = 0;
constexpr uint16_t kStreamContents = 1;
constexpr uint16_t kStreamNew = 2;

struct StreamObject {
  uint64_t number = 0;
  uint16_t how = kStreamChanged;

  // The header's type, flags, mode, length, times and parent; nothing a volume decides for itself,
  // such as where its tree is and the generations its commits stamped.
  ObjectHeader header;
};

struct StreamBlock {
  uint64_t index = 0;

  // A pointer's flags that say how the block is stored: kPointerAlgorithmMask and
  // kPointerStoredMask, for the first block of a compressed chunk. Not kPointerMirrored, which each
  // volume decides.
  uint16_t flags = 0;

  // XXH3-128 of the bytes, which the receiver checks and records in its pointer.
  Check check;
  const uint8_t *bytes = nullptr;
};

struct StreamHoles {
  uint64_t first = 0;
  uint64_t count = 0;
};

struct StreamEnd {
  uint64_t records = 0;
  uint8_t digest[kDigestSize] = {};
};

// Appends a record to a stream.
void writeStreamBegin(std::vector<uint8_t> &into, const StreamBegin &from);
void writeStreamObject(std::vector<uint8_t> &into, const StreamObject &from);
void writeStreamBlock(std::vector<uint8_t> &into, const StreamBlock &from);
void writeStreamHoles(std::vector<uint8_t> &into, const StreamHoles &from);
void writeStreamRemove(std::vector<uint8_t> &into, uint64_t number);
void writeStreamEnd(std::vector<uint8_t> &into, const StreamEnd &from);

// The kind and length of the record at `at`, of which `available` bytes are held; false for a
// header that is not whole yet or names no record any writer makes. The record itself is whole once
// `length` bytes are held.
bool readStreamRecord(const uint8_t *at, size_t available, uint32_t &kind, size_t &length);

// What a whole record of each kind holds; false for one no writer makes. A block's bytes point into
// the record.
bool readStreamBegin(const uint8_t *record, size_t length, StreamBegin &into);
bool readStreamObject(const uint8_t *record, size_t length, StreamObject &into);
bool readStreamBlock(const uint8_t *record, size_t length, StreamBlock &into);
bool readStreamHoles(const uint8_t *record, size_t length, StreamHoles &into);
bool readStreamRemove(const uint8_t *record, size_t length, uint64_t &number);
bool readStreamEnd(const uint8_t *record, size_t length, StreamEnd &into);
} // namespace desktop::filesystem::desktopfs
