/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading mapped files
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <base/vmar.h>
#include <stddef.h>
#include <stdint.h>

namespace desktop::loader {

// A file's pageset mapped for the Loader to read, from its first page.
//
// The Loader reads images and manifests in place, on behalf of every program, so a page that cannot
// be had must not end it as it ends a program (services/files.md#reads-that-fail). From the first
// such page on, the whole file reads as zeroes and is lost, until restoreLostFiles. All of it
// rather than the page, so that a file whose server does not answer is waited for once.
//
// So whatever reads a file must be safe with any contents, which may turn to zeroes between one
// load and the next, and must ask restoreLostFiles before it acts on what it read. A read, and
// everything made from it, is over before the coroutine reading suspends, so a file lost when that
// is asked was lost by whoever asks.
class FileMapping {
public:
  FileMapping() = default;
  ~FileMapping();

  FileMapping(const FileMapping &) = delete;
  FileMapping &operator=(const FileMapping &) = delete;

  // Maps the first `size` bytes, a whole number of pages. Throws what reserving and mapping do, and
  // is called once.
  void map(desktop::base::PagesetRef pages, size_t size);

  uintptr_t start() const { return reservation_.start(); }

private:
  friend void watchFiles();
  friend bool fileLost();
  friend bool restoreLostFiles();

  // Puts zeroes in place of the file if `address` is in it. Called for the fault, on the thread
  // that took it.
  bool lose(uintptr_t address);
  void restore();

  desktop::base::PagesetRef pages_;
  desktop::base::Vmar reservation_;
  size_t size_ = 0;
  bool lost_ = false;
};

// Handles the faults of pages that cannot be had, for the life of the Loader. Called before any
// file is mapped, on the thread that reads them.
void watchFiles();

// Whether a file has been lost since restoreLostFiles last ran, for whoever must not go on with
// what was read and leaves restoring to its caller.
bool fileLost();

// Maps every lost file again, so that the next read asks for its pages again. True if there were
// any, including files whose mappings have gone since, and then what was read of them is not to be
// used.
bool restoreLostFiles();
} // namespace desktop::loader
