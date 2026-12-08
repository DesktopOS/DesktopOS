/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What an operation on a disk says
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <string>

namespace desktop::setup {

// The problems a program can offer a way past: an option to give, or something to do first. Any
// other is kFailed, whose text is all there is to say.
enum class Problem {
  kFailed,

  // No partition is named or identified as asked.
  kNoPartition,

  // The partition holds the running system volume, or /User.
  kRunningSystem,
  kUserVolume,

  // The partition holds something that formatting it, or installing into it, would destroy.
  kHolds,

  // The disk has no GUID partition table, or it or a volume too little free space for what was
  // asked.
  kNoTable,
  kNoSpace,

  // No boot files for the running build, which an install of it copies.
  kNoBootFiles,

  // No system slot; slots on more than one disk; one too small for the system volume.
  kNoSlot,
  kSlotsApart,
  kSlotTooSmall,

  // No EFI system partition on the slots' disk, several with nothing to choose between them by, or
  // one that is not mounted as a FAT volume that can be written.
  kNoEsp,
  kSeveralEsps,
  kEspNotMounted,

  // The only slot an install could write is the running one, until this boot is confirmed.
  kUnconfirmed,

  // The firmware keeps no boot entries this system can change.
  kNoFirmware,

  // The program was not given the right the operation needs.
  kDenied,
};

// What takes long enough to show how far it has got.
enum class Stage {
  kFetching,
  kWriting,
  kChecking,
};

// Where the operations here say what they are doing and why they could not. They print nothing: a
// command-line program prints what it is told, and one with a window shows it. Called on the thread
// the operation runs on.
//
// Each text is a clause or a sentence without its final period, so that a program can add to it.
class Report {
public:
  virtual ~Report() = default;

  // Why an operation failed. It may say so more than once, the cause first.
  virtual void problem(Problem kind, const std::string &text) = 0;

  // Something an operation finished on its way, such as "read back and compared".
  virtual void step(const std::string &text) = 0;

  // How far a stage has got, in bytes. `name` is the file being fetched, or the partition.
  virtual void progress(Stage stage, const std::string &name, uint64_t done, uint64_t total) = 0;

  // Reports a problem, and returns false for the operation to return.
  bool fail(const char *format, ...) __attribute__((format(printf, 2, 3)));
  bool fail(Problem kind, const char *format, ...) __attribute__((format(printf, 3, 4)));

  void done(const char *format, ...) __attribute__((format(printf, 2, 3)));
};
} // namespace desktop::setup
