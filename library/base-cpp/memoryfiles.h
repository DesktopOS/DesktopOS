/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory files in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/pageset.h>
#include <base/system/handle.h>
#include <base/vmar.h>
#include <memory>
#include <mutex>
#include <stddef.h>
#include <stdint.h>

// What a memfd_create() descriptor is, for files.cpp's descriptor table: a handle descriptor whose
// pageset is the file's bytes, with a length, a position and seals beside it. See
// services/files.md#memory-files for the behavior.
namespace desktop::files {

// What every description of one memory file shares: its own fields until it is first passed to
// another process, and from then on a page of their own, which each process holding it maps. Every
// field is read and changed atomically, since other processes change them without this one's lock.
struct MemoryFileState {
  // In bytes. Every page below it is claimed (pagesetAlloc) before it is stored, so a holder may
  // touch any byte below it.
  std::atomic<uint64_t> length{0};
  std::atomic<uint64_t> position{0};

  // F_SEAL_ bits.
  std::atomic<uint32_t> seals{0};
};

class MemoryFile {
public:
  MemoryFile(const MemoryFile &) = delete;
  MemoryFile &operator=(const MemoryFile &) = delete;

  // A new, empty file and the pageset holding it, with every right, which the caller wraps as a
  // handle descriptor. Without `sealable` it starts with F_SEAL_SEAL, so no seal can be added.
  // Returns an errno.
  static int create(bool sealable, base::Pageset &pages, std::unique_ptr<MemoryFile> &made);

  // One passed from another process: its pageset, which the caller keeps and must outlive this, the
  // rights it has, and the page holding the state, which this takes. Returns an errno.
  static int open(PagesetHandle pages, HandleRights rights, base::Pageset state,
                  std::unique_ptr<MemoryFile> &opened);

  // read(), write(), pread(), pwrite() and lseek(), as on a regular file. A write past the end
  // grows the file, and one at an offset past it leaves zeroes between. Results are errno values:
  // EBADF for a write without write rights, EPERM for one the seals refuse, EFBIG past the longest
  // file.
  int read(void *into, size_t count, long *transferred);
  int write(const void *from, size_t count, long *transferred);
  int readAt(void *into, size_t count, uint64_t offset, long *transferred);
  int writeAt(const void *from, size_t count, uint64_t offset, long *transferred);
  int seek(int64_t offset, int whence, int64_t *position);

  // ftruncate(): sets the length. Shrinking zeroes what is cut off, so it reads as zeroes if the
  // file grows over it again, including through a mapping made while it was longer.
  int resize(uint64_t length);

  // posix_fallocate(): grows the file to reach `end`, if it is shorter.
  int allocate(uint64_t end);

  uint64_t length();

  // fcntl(F_ADD_SEALS) when `adding` is nonzero, and F_GET_SEALS: the seals after adding them.
  // EPERM once F_SEAL_SEAL is set, and for a descriptor without write rights; EINVAL for a bit
  // that is not a seal.
  int seal(int adding, int *seals);

  // Whether F_SEAL_WRITE or F_SEAL_FUTURE_WRITE is set, so a shared mapping may not write.
  bool writeSealed();

  // A handle to the page holding the state, for passing the descriptor to another process, which
  // shares the length, position and seals from then on. Moves them into the page the first time.
  int share(Handle *state);

private:
  MemoryFile(PagesetHandle pages, HandleRights rights, uint64_t claimed);

  // Whether a write may change the bytes: EBADF without write rights, EPERM when sealed.
  int writable() const;

  // Copies `count` bytes in at `at`, growing the file to reach them, and sets `copied` to how many.
  int store(const void *from, size_t count, uint64_t at, size_t &copied);

  // Grows the pageset and claims its pages to reach `end`.
  int claim(uint64_t end);

  // How many of `count` bytes from `at` can be read, with the mapping reaching them.
  int readable(uint64_t at, size_t count, size_t &available);

  // Guards the mapping, `claimed_`, and which state `state_` points at. Held for no wait.
  std::mutex lock_;

  // The pageset is the handle descriptor's: it outlives this.
  PagesetHandle pages_;
  HandleRights rights_;

  // Pages below this are claimed. Claiming is never undone, so it only grows.
  uint64_t claimed_;

  MemoryFileState ownState_;
  MemoryFileState *state_ = &ownState_;
  base::Pageset statePages_;
  base::Vmar stateMapping_;

  // The pageset mapped read-only for read(), from its start: an offset in the file is an offset in
  // the mapping. Mapped again larger when the file grows past it.
  base::Vmar reservation_;
  const uint8_t *at_ = nullptr;
};
} // namespace desktop::files
