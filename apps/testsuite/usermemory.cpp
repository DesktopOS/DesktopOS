/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   User memory
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <base/system/channel.h>
#include <base/system/exception.h>
#include <base/system/handle.h>
#include <base/system/pageset.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#include <stdint.h>
#include <string.h>
#include <thread>

// How the kernel checks the pointers system calls are given: as part of each copy, so a pointer
// outside the user half fails rather than being walked, and a mapping changed while a call waits
// is checked as it is when the call writes its result. See kernel/memory/memory.md#user-memory.
namespace desktop {
int testUserMemory();

namespace {
constexpr size_t kPage = 0x1000;

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("User memory: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

// Pointers a process can pass that are not its memory: the first address past the user half, the
// kernel half, and the kernel's direct map of physical memory.
const uintptr_t kNotUser[] = {kUserImageLimit, 0xffff800000000000, 0xffffff0000000000};

// Calls whose first use of a pointer argument is a copy, each given an address outside the caller's
// memory, which the copy must refuse before walking any page table.
int checkKernelPointers() {
  int failures = 0;

  PagesetHandle pageset;
  failures +=
      expect(base::pagesetCreate(kPage, 0, &pageset), SystemCallError::kSuccess, "pagesetCreate");

  for (auto address : kNotUser) {
    auto *pointer = reinterpret_cast<uint64_t *>(address);
    auto *size = reinterpret_cast<size_t *>(address);
    char buffer[16] = {};
    size_t length = sizeof(buffer);

    failures += expect(base::exceptionRaise(1, pointer, 1), SystemCallError::kFault,
                       "exceptionRaise with data outside user memory");
    failures += expect(base::pagesetWrite(pageset, 0, buffer, size), SystemCallError::kFault,
                       "pagesetWrite with a size outside user memory");
    failures += expect(base::pagesetWrite(pageset, 0, pointer, &length), SystemCallError::kFault,
                       "pagesetWrite from outside user memory");
    length = sizeof(buffer);
    failures += expect(
        base::processReadMemory(kCurrentProcess, reinterpret_cast<uintptr_t>(buffer), buffer, size),
        SystemCallError::kFault, "processReadMemory with a size outside user memory");
    failures += expect(base::processWriteMemory(
                           kCurrentProcess, reinterpret_cast<uintptr_t>(buffer), pointer, &length),
                       SystemCallError::kFault, "processWriteMemory from outside user memory");
    failures += expect(base::threadWriteState(kCurrentThread, ThreadStateKind::kGeneral, pointer,
                                              sizeof(ThreadGeneralState)),
                       SystemCallError::kFault, "threadWriteState from outside user memory");
    failures +=
        expect(base::threadContinue(reinterpret_cast<const ThreadGeneralState *>(pointer), nullptr),
               SystemCallError::kFault, "threadContinue from outside user memory");
  }

  (void)base::handleClose(pageset);
  return failures;
}

// A call checks its reply buffer, then waits. While it waits, the caller's other thread maps a
// read-only page where the buffer was, as a process could map a library every process shares, and
// answers the call itself. The reply must not reach the page.
int checkReplyRemapped() {
  int failures = 0;

  ChannelHandle caller;
  ChannelHandle server;
  failures +=
      expect(base::channelCreate(&caller, &server), SystemCallError::kSuccess, "channelCreate");

  // The page others would share, filled with a pattern and seen here only read-only.
  PagesetHandle shared;
  failures +=
      expect(base::pagesetCreate(kPage, 0, &shared), SystemCallError::kSuccess, "pagesetCreate");
  failures +=
      expect(base::pagesetAlloc(shared, 0, kPage), SystemCallError::kSuccess, "pagesetAlloc");
  uint8_t pattern[kPage];
  memset(pattern, 0x5a, sizeof(pattern));
  size_t length = sizeof(pattern);
  failures += expect(base::pagesetWrite(shared, 0, pattern, &length), SystemCallError::kSuccess,
                     "filling the shared page");

  auto mapReadOnly = [&](VmarHandle vmar, uintptr_t at, uintptr_t &start) {
    VmarMapRequest request{};
    request.vmar = vmar;
    request.requestedStart = at;
    request.size = kPage;
    request.protection = MemoryPermissions::kRead;
    request.maximumProtection = MemoryPermissions::kRead;
    request.cache = MemoryCache::kWriteBack;
    request.pageset = shared;
    return base::vmarMap(&request, &start);
  };

  uintptr_t viewStart = 0;
  VmarHandle view;
  failures += expect(base::vmarReserve(kCurrentAddressSpace, kPage, 0, &viewStart, &view),
                     SystemCallError::kSuccess, "reserving the view");
  failures += expect(mapReadOnly(view, viewStart, viewStart), SystemCallError::kSuccess,
                     "mapping the view");

  // The reply buffer, writable when the call checks it.
  uintptr_t bufferStart = 0;
  VmarHandle buffer;
  failures += expect(base::vmarReserve(kCurrentAddressSpace, kPage, 0, &bufferStart, &buffer),
                     SystemCallError::kSuccess, "reserving the reply buffer");
  VmarAllocRequest allocation{};
  allocation.vmar = buffer;
  allocation.requestedStart = bufferStart;
  allocation.size = kPage;
  allocation.protection = MemoryPermissions::kReadWrite;
  allocation.maximumProtection = MemoryPermissions::kReadWrite;
  failures += expect(base::vmarAlloc(&allocation, &bufferStart), SystemCallError::kSuccess,
                     "allocating the reply buffer");
  if (failures) {
    return failures;
  }

  struct Message {
    uint32_t txid;
    uint32_t value;
  };

  Message sent{7, 0};
  ChannelCallArguments call{};
  call.bytes = &sent;
  call.size = sizeof(sent);
  call.replyBytes = reinterpret_cast<void *>(bufferStart);
  call.replySize = sizeof(Message);

  auto status = SystemCallError::kUnexpected;
  std::thread calling([&] { status = base::channelCall(caller, &call, kDeadlineNever); });

  // The call has checked its buffer once its message has arrived.
  Message received{};
  for (;;) {
    size_t size = sizeof(received);
    size_t none = 0;
    auto read = base::channelRead(server, &received, &size, nullptr, &none);
    if (read != SystemCallError::kNotReady) {
      failures += expect(read, SystemCallError::kSuccess, "reading the call");
      break;
    }
    std::this_thread::yield();
  }

  failures += expect(base::vmarFree(buffer, bufferStart, kPage), SystemCallError::kSuccess,
                     "freeing the reply buffer");
  uintptr_t remapped = 0;
  failures += expect(mapReadOnly(buffer, bufferStart, remapped), SystemCallError::kSuccess,
                     "mapping the shared page over it");

  // Read, so the page is present when the reply is copied, as a library's pages in use are. An
  // absent one would send the copy to the fault path, which refuses a write to it.
  if (*reinterpret_cast<volatile const uint8_t *>(bufferStart) != pattern[0]) {
    base::logError("User memory: the shared page did not show its contents.");
    ++failures;
  }

  Message answer{received.txid, 0xa5a5a5a5};
  failures += expect(base::channelWrite(server, &answer, sizeof(answer), nullptr, 0),
                     SystemCallError::kSuccess, "replying");
  calling.join();

  failures += expect(status, SystemCallError::kFault, "a call whose reply buffer became read-only");
  if (memcmp(reinterpret_cast<const void *>(viewStart), pattern, sizeof(pattern)) != 0) {
    base::logError("User memory: a reply was written into a page mapped read-only.");
    ++failures;
  }

  (void)base::handleClose(buffer);
  (void)base::handleClose(view);
  (void)base::handleClose(shared);
  (void)base::handleClose(caller);
  (void)base::handleClose(server);
  return failures;
}

// Cache maintenance over a program's own memory, which the kernel does by the program's addresses
// rather than through the direct map. Where the kernel runs with SMAP or Privileged Access Never,
// an access by those addresses would fault in the kernel, so this shows the instructions are ones
// neither restricts.
int checkCacheMaintenance() {
  alignas(64) static char buffer[3 * 64];
  memset(buffer, 0x5a, sizeof(buffer));

  auto failures = expect(base::cacheWriteback(buffer + 1, sizeof(buffer) - 2),
                         SystemCallError::kSuccess, "cacheWriteback");
  failures += expect(base::cacheInvalidate(buffer, sizeof(buffer)), SystemCallError::kSuccess,
                     "cacheInvalidate");
  if (buffer[0] != 0x5a || buffer[sizeof(buffer) - 1] != 0x5a) {
    base::logError("User memory: cache maintenance changed what the buffer held.");
    ++failures;
  }
  return failures;
}
} // namespace

int testUserMemory() {
  auto failures = checkReplyRemapped();
  failures += checkKernelPointers();
  failures += checkCacheMaintenance();
  return failures;
}
} // namespace desktop
