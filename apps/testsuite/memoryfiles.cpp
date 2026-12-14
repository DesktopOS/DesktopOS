/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory files
 *   Desktop Test Suite
 **********************************************************/
#include <base/files.h>
#include <base/log.h>
#include <base/system/object.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

// memfd_create through the C library: reading, writing, seeking and changing the length as a
// regular file, holes and cut-off bytes reading as zeroes, mappings sharing the bytes, a large
// sparse file, seals, and a descriptor passed over a local socket sharing the length, position and
// seals. See services/files.md#memory-files.
namespace desktop {
int testMemoryFiles();

namespace {

constexpr size_t kPage = 4096;

int failed(const char *what) {
  base::logError("Memory files: %s (errno %d).", what, errno);
  return 1;
}

off_t sizeOf(int descriptor) {
  struct stat status{};
  return fstat(descriptor, &status) ? -1 : status.st_size;
}

bool zeroes(const char *bytes, size_t count) {
  for (size_t index = 0; index < count; ++index) {
    if (bytes[index]) {
      return false;
    }
  }
  return true;
}

int checkFile() {
  int failures = 0;
  int file = memfd_create("test", MFD_CLOEXEC);
  if (file < 0) {
    return failed("memfd_create failed");
  }

  struct stat status{};
  if (fstat(file, &status) || !S_ISREG(status.st_mode) || status.st_size) {
    failures += failed("a new memory file was not an empty regular file");
  }

  char bytes[32] = {};
  if ((write(file, "hello world", 11) != 11) || (lseek(file, 0, SEEK_CUR) != 11) ||
      (sizeOf(file) != 11)) {
    failures += failed("a write did not move the position and the length");
  }
  if ((lseek(file, 0, SEEK_SET) != 0) || (read(file, bytes, sizeof(bytes)) != 11) ||
      memcmp(bytes, "hello world", 11) || (read(file, bytes, sizeof(bytes)) != 0)) {
    failures += failed("what was written did not read back to the end");
  }
  if ((lseek(file, -5, SEEK_END) != 6) || (read(file, bytes, 5) != 5) ||
      memcmp(bytes, "world", 5)) {
    failures += failed("SEEK_END did not seek from the length");
  }

  // A write past the end leaves zeroes between, and pread and pwrite leave the position alone.
  auto position = lseek(file, 0, SEEK_CUR);
  if ((pwrite(file, "end", 3, 2 * kPage) != 3) || (sizeOf(file) != 2 * kPage + 3) ||
      (lseek(file, 0, SEEK_CUR) != position)) {
    failures += failed("pwrite past the end did not grow the file alone");
  }
  if ((pread(file, bytes, sizeof(bytes), 11) != sizeof(bytes)) || !zeroes(bytes, sizeof(bytes)) ||
      (pread(file, bytes, sizeof(bytes), 2 * kPage) != 3) || memcmp(bytes, "end", 3)) {
    failures += failed("a hole did not read as zeroes");
  }

  // Shrinking cuts the bytes off, and growing back over them reads zeroes.
  if (ftruncate(file, 4) || (sizeOf(file) != 4) || ftruncate(file, 2 * kPage + 3) ||
      (pread(file, bytes, 8, 0) != 8) || memcmp(bytes, "hell\0\0\0\0", 8) ||
      (pread(file, bytes, 3, 2 * kPage) != 3) || !zeroes(bytes, 3)) {
    failures += failed("bytes cut off by ftruncate came back");
  }

  // A mapping shares the bytes both ways.
  auto *mapped =
      static_cast<char *>(mmap(nullptr, 2 * kPage, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
  if (mapped == MAP_FAILED) {
    failures += failed("a memory file did not map");
  } else {
    memcpy(mapped + kPage, "mapped", 6);
    if ((pread(file, bytes, 6, kPage) != 6) || memcmp(bytes, "mapped", 6) ||
        (pwrite(file, "written", 7, 100) != 7) || memcmp(mapped + 100, "written", 7)) {
      failures += failed("a mapping did not share the bytes");
    }
    munmap(mapped, 2 * kPage);
  }

  // Always ready, as a regular file is.
  pollfd entry{file, POLLIN | POLLOUT, 0};
  if ((poll(&entry, 1, 0) != 1) || (entry.revents != (POLLIN | POLLOUT))) {
    failures += failed("a memory file was not ready");
  }

  // Its descriptor holds its pageset.
  const auto *files = base::fileOperations();
  Handle held;
  HandleRights rights;
  ObjectInfo about{};
  if (!files || !files->readHandle || files->readHandle(file, &held, &rights) ||
      (base::objectInfo(held, &about) != SystemCallError::kSuccess) ||
      (about.type != ObjectType::kPageset)) {
    failures += failed("a memory file's descriptor did not hold a pageset");
  } else {
    (void)base::handleClose(held);
  }
  close(file);

  // As Linux checks them.
  char longName[300];
  memset(longName, 'n', sizeof(longName) - 1);
  longName[sizeof(longName) - 1] = 0;
  if ((memfd_create("test", 0x100) != -1) || (errno != EINVAL) ||
      (memfd_create(longName, 0) != -1) || (errno != EINVAL)) {
    failures += failed("unknown flags or a long name were not refused");
  }
  return failures;
}

// As ANV's state tables are: 1 GB, mapped whole, of which only what is touched costs memory.
int checkLarge() {
  int failures = 0;
  constexpr size_t kLarge = size_t{1} << 30;
  int file = memfd_create("large", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if ((file < 0) || ftruncate(file, kLarge) || (sizeOf(file) != static_cast<off_t>(kLarge))) {
    if (file >= 0) {
      close(file);
    }
    return failed("a memory file did not grow to 1 GB");
  }

  auto *mapped =
      static_cast<char *>(mmap(nullptr, kLarge, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
  if (mapped == MAP_FAILED) {
    failures += failed("1 GB of a memory file did not map");
  } else {
    mapped[kLarge / 2] = 'x';
    char byte = 0;
    if ((pread(file, &byte, 1, kLarge / 2) != 1) || (byte != 'x') || mapped[kLarge - 1]) {
      failures += failed("a large mapping did not share its bytes");
    }
    munmap(mapped, kLarge);
  }
  close(file);
  return failures;
}

int checkSeals() {
  int failures = 0;
  int unsealable = memfd_create("unsealable", 0);
  int file = memfd_create("sealed", MFD_ALLOW_SEALING);
  if ((unsealable < 0) || (file < 0)) {
    return failed("memfd_create failed");
  }

  if ((fcntl(unsealable, F_GET_SEALS) != F_SEAL_SEAL) ||
      (fcntl(unsealable, F_ADD_SEALS, F_SEAL_WRITE) != -1) || (errno != EPERM)) {
    failures += failed("a memory file made without sealing took a seal");
  }
  if ((fcntl(file, F_GET_SEALS) != 0) || (fcntl(file, F_ADD_SEALS, 0x1000) != -1) ||
      (errno != EINVAL)) {
    failures += failed("a sealable file did not start unsealed, or took an unknown seal");
  }

  if ((write(file, "0123456789", 10) != 10) ||
      fcntl(file, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) ||
      (fcntl(file, F_GET_SEALS) != (F_SEAL_SHRINK | F_SEAL_GROW))) {
    failures += failed("seals were not added");
  }
  if ((ftruncate(file, 5) != -1) || (errno != EPERM) || (ftruncate(file, 20) != -1) ||
      (errno != EPERM) || (pwrite(file, "x", 1, 10) != -1) || (errno != EPERM)) {
    failures += failed("the length changed under F_SEAL_SHRINK and F_SEAL_GROW");
  }
  if ((pwrite(file, "ab", 2, 0) != 2) || (sizeOf(file) != 10)) {
    failures += failed("a write within a sealed length failed");
  }

  // Sealed against writes: neither write() nor a writable shared mapping, though a private one
  // still is.
  if (fcntl(file, F_ADD_SEALS, F_SEAL_WRITE) || (pwrite(file, "c", 1, 0) != -1) ||
      (errno != EPERM)) {
    failures += failed("a write was taken under F_SEAL_WRITE");
  }
  if (mmap(nullptr, kPage, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0) != MAP_FAILED) {
    failures += failed("a write-sealed file mapped shared for writing");
  }
  auto *copy =
      static_cast<char *>(mmap(nullptr, kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE, file, 0));
  if (copy == MAP_FAILED) {
    failures += failed("a write-sealed file did not map privately");
  } else {
    copy[0] = 'z';
    char byte = 0;
    if ((pread(file, &byte, 1, 0) != 1) || (byte != 'a')) {
      failures += failed("a private mapping wrote a sealed file");
    }
    munmap(copy, kPage);
  }

  if (fcntl(file, F_ADD_SEALS, F_SEAL_SEAL) || (fcntl(file, F_ADD_SEALS, F_SEAL_GROW) != -1) ||
      (errno != EPERM)) {
    failures += failed("a seal was added after F_SEAL_SEAL");
  }

  int ends[2];
  if (!pipe(ends)) {
    if ((fcntl(ends[0], F_GET_SEALS) != -1) || (errno != EINVAL)) {
      failures += failed("a pipe reported seals");
    }
    close(ends[0]);
    close(ends[1]);
  }
  close(unsealable);
  close(file);
  return failures;
}

// Passed over a local socket, the descriptor is a new description in the receiver that shares the
// pages, the length, the position and the seals with the sender's.
int checkPassing() {
  int failures = 0;
  int carrier[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, carrier)) {
    return failed("socketpair failed");
  }
  int file = memfd_create("passed", MFD_ALLOW_SEALING);
  if ((file < 0) || (write(file, "abcdef", 6) != 6) || (lseek(file, 0, SEEK_SET) != 0)) {
    close(carrier[0]);
    close(carrier[1]);
    return failed("a memory file to pass could not be made");
  }

  char byte = 'x';
  iovec vector{&byte, 1};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
  msghdr message{};
  message.msg_iov = &vector;
  message.msg_iovlen = 1;
  message.msg_control = control;
  message.msg_controllen = sizeof(control);
  auto *header = CMSG_FIRSTHDR(&message);
  header->cmsg_level = SOL_SOCKET;
  header->cmsg_type = SCM_RIGHTS;
  header->cmsg_len = CMSG_LEN(sizeof(int));
  memcpy(CMSG_DATA(header), &file, sizeof(int));

  int received = -1;
  if (sendmsg(carrier[0], &message, 0) == 1) {
    memset(control, 0, sizeof(control));
    message.msg_controllen = sizeof(control);
    if ((recvmsg(carrier[1], &message, 0) == 1) && (header = CMSG_FIRSTHDR(&message)) &&
        (header->cmsg_type == SCM_RIGHTS)) {
      memcpy(&received, CMSG_DATA(header), sizeof(int));
    }
  }
  if (received < 0) {
    failures += failed("a memory file was not passed");
  } else {
    char bytes[8] = {};
    if ((sizeOf(received) != 6) || (read(received, bytes, 3) != 3) || memcmp(bytes, "abc", 3) ||
        (lseek(file, 0, SEEK_CUR) != 3)) {
      failures += failed("a passed memory file did not share the length and position");
    }
    if ((pwrite(received, "ghij", 4, 6) != 4) || (sizeOf(file) != 10) ||
        (pread(file, bytes, 4, 6) != 4) || memcmp(bytes, "ghij", 4)) {
      failures += failed("growth through a passed memory file was not shared");
    }
    if (fcntl(received, F_ADD_SEALS, F_SEAL_GROW) || (fcntl(file, F_GET_SEALS) != F_SEAL_GROW) ||
        (write(file, "k", 1) != 1) || (pwrite(file, "l", 1, 10) != -1) || (errno != EPERM)) {
      failures += failed("a seal added through a passed memory file was not shared");
    }
    close(received);
  }
  close(file);
  close(carrier[0]);
  close(carrier[1]);
  return failures;
}
} // namespace

int testMemoryFiles() { return checkFile() + checkLarge() + checkSeals() + checkPassing(); }
} // namespace desktop
