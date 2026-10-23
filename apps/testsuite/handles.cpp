/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Describing and replacing handles
 *   Desktop Test Suite
 **********************************************************/
#include <base/clock.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/pager.h>
#include <base/system/pageset.h>
#include <base/system/port.h>
#include <base/system/process.h>
#include <base/system/time.h>
#include <base/system/vmar.h>
#include <stdint.h>
#include <unistd.h>
#include <vector>

// What objectInfo reports about a handle and its object, and what handleReplace does to one. See
// common-include/base/system/object.h and handle.h.
namespace desktop {
int testHandleInfo();

namespace {

constexpr size_t kPageSize = 0x1000;

int report(const char *what) {
  base::logError("Handle info: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Handle info: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

// objectInfo, reporting failure; `info` is zeroed first so a failed call cannot pass a check.
bool describe(Handle handle, ObjectInfo &info) {
  info = {};
  return base::objectInfo(handle, &info) == SystemCallError::kSuccess;
}

constexpr auto kCreatorRights = PagesetRights::kAll & ~PagesetRights::kRevoke;

// An anonymous pageset, revocable and not, and what changes as it grows, is offered and revoked.
int checkPageset() {
  int failures = 0;

  PagesetHandle pages;
  failures += expect(base::pagesetCreate(kPageSize + 1, 0, &pages), SystemCallError::kSuccess,
                     "creating a pageset");

  ObjectInfo info;
  if (!describe(pages, info)) {
    return failures + report("a new pageset could not be described");
  }

  if ((info.type != ObjectType::kPageset) || (info.pageset.size != 2 * kPageSize) ||
      (info.pageset.source != PagesetSource::kAnonymous) || (info.id == 0) ||
      (info.rights.as<PagesetRights>() != kCreatorRights)) {
    failures += report("a new pageset was described wrongly");
  }

  if ((info.pageset.flags & kPagesetRevocable) || !(info.pageset.flags & kPagesetResizable) ||
      (info.pageset.flags & (kPagesetRevoked | kPagesetVolatile | kPagesetCacheFixed))) {
    failures += report("a new pageset had the wrong flags");
  }

  // Nothing holds kRevoke, so not even the creator can revoke it.
  failures += expect(base::pagesetRevoke(pages), SystemCallError::kAccessDenied,
                     "revoking a pageset created without kPagesetRevocable");

  failures += expect(base::pagesetResize(pages, 4 * kPageSize), SystemCallError::kSuccess,
                     "growing a pageset");
  bool retained = false;
  failures += expect(base::pagesetSetVolatile(pages, true, &retained), SystemCallError::kSuccess,
                     "offering a pageset");
  if (!describe(pages, info) || (info.pageset.size != 4 * kPageSize) ||
      !(info.pageset.flags & kPagesetVolatile)) {
    failures += report("a grown, offered pageset was described wrongly");
  }
  base::pagesetSetVolatile(pages, false, &retained);
  base::handleClose(pages);

  failures += expect(base::pagesetCreate(kPageSize, 2, &pages), SystemCallError::kInvalid,
                     "creating a pageset with an unknown option");

  PagesetHandle revocable;
  failures += expect(base::pagesetCreate(kPageSize, kPagesetRevocable, &revocable),
                     SystemCallError::kSuccess, "creating a revocable pageset");
  if (!describe(revocable, info) || !(info.pageset.flags & kPagesetRevocable) ||
      (info.rights.as<PagesetRights>() != PagesetRights::kAll)) {
    failures += report("a revocable pageset was described wrongly");
  }

  // A duplicate without kRevoke still reports the pageset revocable: another handle can revoke it.
  PagesetHandle reader;
  failures += expect(base::handleDuplicate(revocable, PagesetRights::kRead, &reader),
                     SystemCallError::kSuccess, "duplicating a revocable pageset");
  if (!describe(reader, info) || !(info.pageset.flags & kPagesetRevocable) ||
      (info.rights.as<PagesetRights>() != PagesetRights::kRead)) {
    failures += report("a weaker handle to a revocable pageset was described wrongly");
  }

  failures += expect(base::pagesetRevoke(revocable), SystemCallError::kSuccess,
                     "revoking a revocable pageset");
  if (!describe(reader, info) || !(info.pageset.flags & kPagesetRevoked)) {
    failures += report("a revoked pageset was not described as revoked");
  }

  base::handleClose(reader);
  base::handleClose(revocable);
  return failures;
}

// Memory the kernel loaded at boot, and memory a pager serves: the two other sources.
int checkSources() {
  int failures = 0;

  ObjectInfo info;
  auto archive = base::Pageset::bootArchive();
  if (!describe(archive, info) || (info.pageset.source != PagesetSource::kPhysical) ||
      (info.pageset.flags & (kPagesetResizable | kPagesetRevocable)) || !info.pageset.size ||
      (info.pageset.size % kPageSize)) {
    failures += report("the boot archive was described wrongly");
  }
  if (hasRights(info.rights.as<PagesetRights>(), PagesetRights::kWrite)) {
    failures += report("the boot archive's handle could write");
  }

  PortHandle port;
  PagerHandle pager;
  PagesetHandle paged;
  if ((base::portCreate(&port) != SystemCallError::kSuccess) ||
      (base::pagerCreate(port, &pager) != SystemCallError::kSuccess) ||
      (base::pagerCreatePageset(pager, 1, 3 * kPageSize, &paged) != SystemCallError::kSuccess)) {
    return failures + report("a pager-backed pageset could not be created");
  }

  if (!describe(paged, info) || (info.pageset.source != PagesetSource::kPager) ||
      (info.pageset.size != 3 * kPageSize) || (info.pageset.flags & kPagesetRevocable) ||
      !(info.pageset.flags & kPagesetResizable) ||
      hasRights(info.rights.as<PagesetRights>(), PagesetRights::kRevoke)) {
    failures += report("a pager-backed pageset was described wrongly");
  }

  base::handleClose(paged);
  base::handleClose(pager);
  base::handleClose(port);
  return failures;
}

// Object IDs: the same for every handle to one object, including one that crossed a channel, and a
// process's or thread's is the ID the C library reports.
int checkIdentity() {
  int failures = 0;

  ObjectInfo process;
  ObjectInfo thread;
  if (!describe(kCurrentProcess, process) || !describe(kCurrentThread, thread)) {
    return report("the reserved handles could not be described");
  }

  if ((process.type != ObjectType::kProcess) ||
      (process.rights.as<ProcessRights>() != ProcessRights::kAll) ||
      (process.id != static_cast<uint64_t>(getpid())) ||
      (process.process.parentId != static_cast<uint64_t>(getppid()))) {
    failures += report("this process was described wrongly");
  }

  // When it was created: before now on the monotonic clock, and the same in the process list.
  uint64_t now = 0;
  ProcessListEntry listed{};
  size_t count = 1;
  if ((base::clockGet(Clock::kMonotonic, &now) != SystemCallError::kSuccess) ||
      !process.process.createdNanoseconds || (process.process.createdNanoseconds > now) ||
      (base::processList(process.id, &listed, &count) != SystemCallError::kSuccess) ||
      (count != 1) || (listed.createdNanoseconds != process.process.createdNanoseconds)) {
    failures += report("this process's creation time was described wrongly");
  }

  if ((thread.type != ObjectType::kThread) || (thread.thread.processId != process.id) ||
      (thread.id == process.id)) {
    failures += report("this thread was described wrongly");
  }

  ObjectInfo space;
  if (!describe(kCurrentAddressSpace, space) || (space.type != ObjectType::kAddressSpace) ||
      (space.id == process.id)) {
    failures += report("this address space was described wrongly");
  }

  auto first = base::Pageset::create(kPageSize);
  auto second = base::Pageset::create(kPageSize);
  auto again = first.duplicate(PagesetRights::kTransfer | PagesetRights::kRead);
  auto firstId = first.id();
  if ((firstId != again.id()) || (firstId != first.id()) || (firstId == second.id())) {
    failures += report("pageset IDs did not tell the objects apart");
  }

  // kSameRights copies whatever the original holds, which for a pageset made without
  // kPagesetRevocable is not kAll.
  auto same = first.duplicate();
  if ((same.id() != firstId) || (same.info().rights.as<PagesetRights>() != kCreatorRights)) {
    failures += report("duplicating with kSameRights gave the wrong rights");
  }

  // Sent to the other end of a channel, the handle is a new number for the same object.
  ChannelHandle ends[2];
  if (base::channelCreate(&ends[0], &ends[1]) != SystemCallError::kSuccess) {
    return failures + report("a channel could not be created");
  }

  Handle sent = again.release();
  failures += expect(base::channelWrite(ends[0], nullptr, 0, &sent, 1), SystemCallError::kSuccess,
                     "sending a pageset");

  HandleInfo received{};
  size_t bytes = 0;
  size_t handles = 1;
  failures += expect(base::channelRead(ends[1], nullptr, &bytes, &received, &handles),
                     SystemCallError::kSuccess, "receiving a pageset");

  ObjectInfo info;
  if ((handles != 1) || !describe(received.handle, info) || (info.id != first.id()) ||
      (info.pageset.size != kPageSize) ||
      (info.rights.as<PagesetRights>() != (PagesetRights::kTransfer | PagesetRights::kRead))) {
    failures += report("a received pageset was described wrongly");
  }

  // The ends are distinct objects, and each names the other.
  ObjectInfo near;
  ObjectInfo far;
  if (!describe(ends[0], near) || !describe(ends[1], far) || (near.id == far.id) ||
      (near.type != ObjectType::kChannel)) {
    failures += report("channel ends were described wrongly");
  }
  if ((near.channel.peerId != far.id) || (far.channel.peerId != near.id)) {
    failures += report("channel ends did not name each other");
  }

  base::handleClose(received.handle);
  base::handleClose(ends[1]);

  // Once the far end is gone, there is no peer to name.
  if (!describe(ends[0], near) || near.channel.peerId) {
    failures += report("a channel whose far end closed still named it");
  }
  base::handleClose(ends[0]);

  failures += expect(base::objectInfo(sent, &info), SystemCallError::kBadFile,
                     "describing a handle that was sent away");
  failures += expect(base::objectInfo(kCurrentProcess, nullptr), SystemCallError::kFault,
                     "describing into a null pointer");
  return failures;
}

// handleReplace drops rights in place, without kDuplicate, and leaves the handle alone when
// refused.
int checkReplace() {
  int failures = 0;

  PagesetHandle pages;
  if (base::pagesetCreate(kPageSize, 0, &pages) != SystemCallError::kSuccess) {
    return report("a pageset could not be created");
  }

  // Without kDuplicate, which replacing does not need.
  constexpr auto kNarrow = PagesetRights::kTransfer | PagesetRights::kObserve |
                           PagesetRights::kRead | PagesetRights::kWrite;
  PagesetHandle narrowed;
  failures += expect(base::handleReplace(pages, kNarrow, &narrowed), SystemCallError::kSuccess,
                     "dropping rights");

  ObjectInfo info;
  failures += expect(base::objectInfo(pages, &info), SystemCallError::kBadFile,
                     "describing a replaced handle");
  if (!describe(narrowed, info) || (info.rights.as<PagesetRights>() != kNarrow)) {
    failures += report("a replaced handle had the wrong rights");
  }
  auto id = info.id;

  PagesetHandle widened;
  failures += expect(base::handleReplace(narrowed, PagesetRights::kAll, &widened),
                     SystemCallError::kAccessDenied, "asking for rights the handle lacks");
  failures += expect(base::handleReplace(pages, PagesetRights::kRead, &widened),
                     SystemCallError::kBadFile, "replacing a replaced handle");

  // The refused call left the handle as it was, and replacing into the same variable works.
  failures += expect(base::handleReplace(narrowed, PagesetRights::kRead, &narrowed),
                     SystemCallError::kSuccess, "replacing a handle without kDuplicate");
  if (!describe(narrowed, info) || (info.rights.as<PagesetRights>() != PagesetRights::kRead) ||
      (info.id != id)) {
    failures += report("a handle replaced twice was described wrongly");
  }
  base::handleClose(narrowed);

  ProcessHandle self;
  failures += expect(base::handleReplace(kCurrentProcess, ProcessRights::kNone, &self),
                     SystemCallError::kInvalid, "replacing a reserved handle");

  // A binding made through the old handle is cancelled with it, as closing would.
  PortHandle port;
  ChannelHandle ends[2];
  if ((base::portCreate(&port) != SystemCallError::kSuccess) ||
      (base::channelCreate(&ends[0], &ends[1]) != SystemCallError::kSuccess)) {
    return failures + report("a port and channel could not be created");
  }

  failures += expect(base::objectWaitAsync(ends[0], port, 7, kSignalReady, 0),
                     SystemCallError::kSuccess, "watching a channel end");
  ChannelHandle reader;
  failures +=
      expect(base::handleReplace(ends[0], ChannelRights::kRead | ChannelRights::kObserve, &reader),
             SystemCallError::kSuccess, "replacing a watched channel end");

  PortPacket packet{};
  size_t count = 1;
  failures +=
      expect(base::portWait(port, &packet, &count,
                            base::systemDeadline(base::deadlineAfter(std::chrono::seconds(1)))),
             SystemCallError::kSuccess, "waiting for the cancelled binding");
  if ((count != 1) || (packet.key != 7) ||
      (packet.status != static_cast<int32_t>(SystemCallError::kCanceled))) {
    failures += report("replacing a watched handle did not cancel its binding");
  }

  base::handleClose(reader);
  base::handleClose(ends[1]);
  base::handleClose(port);

  // The base library's form keeps ownership on the wrapper.
  auto owned = base::Pageset::create(kPageSize);
  owned.replace(PagesetRights::kRead | PagesetRights::kTransfer);
  if (owned.info().rights.as<PagesetRights>() !=
      (PagesetRights::kRead | PagesetRights::kTransfer)) {
    failures += report("Owned::replace left the wrong rights");
  }

  return failures;
}
// Values that name nothing are refused rather than acted on as whatever they index: zero, which a
// caller that never initialized the value passes; generation one of the last slot the table can
// have, which it would have to be full to reach; and generation zero of a slot past the reserved
// handles, which no installed handle has. The last slot rather than the first, which the C
// library's reservation occupies: the handle must be one nothing will fill.
int checkNamedNothing() {
  int failures = 0;
  failures += expect(base::handleClose(Handle(0)), SystemCallError::kBadFile, "closing zero");
  failures += expect(base::handleClose(Handle((uint64_t{1} << 32) | 0xffffffbf)),
                     SystemCallError::kBadFile, "closing the last slot");
  failures +=
      expect(base::handleClose(Handle(4)), SystemCallError::kBadFile, "closing generation zero");
  return failures;
}

// More handles than a 16-bit slot could number, every one usable, and each refused once closed.
int checkManyHandles() {
  constexpr size_t kCount = 0x10000 + 0x1000;

  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return report("a port could not be created");
  }

  int failures = 0;
  std::vector<PortHandle> held;
  held.reserve(kCount);
  while (held.size() < kCount) {
    PortHandle duplicate;
    if (auto status = base::handleDuplicate(port, kSameRights, &duplicate);
        status != SystemCallError::kSuccess) {
      base::logError("Handle info: duplicate %zu of %zu returned %d.", held.size(), kCount,
                     static_cast<int>(status));
      ++failures;
      break;
    }

    held.push_back(duplicate);
  }

  ObjectInfo first;
  ObjectInfo last;
  if (!held.empty() &&
      (!describe(port, first) || !describe(held.back(), last) || (first.id != last.id))) {
    failures += report("the last of many duplicates did not name the port");
  }

  for (auto handle : held) {
    failures += expect(base::handleClose(handle), SystemCallError::kSuccess, "closing a duplicate");
  }

  if (!held.empty()) {
    failures += expect(base::handleClose(held.back()), SystemCallError::kBadFile,
                       "closing a closed duplicate");
  }

  base::handleClose(port);
  return failures;
}

// Whether a pageset reads as unused, reporting a mismatch.
int expectUnused(PagesetHandle pages, bool wanted, const char *when) {
  uint32_t signals = 0;
  if (base::objectSignals(pages, &signals) != SystemCallError::kSuccess) {
    return report("a pager-backed pageset's signals could not be read");
  }

  if (((signals & kSignalUnused) != 0) == wanted) {
    return 0;
  }

  base::logError("Handle info: a pager-backed pageset was %s %s.", wanted ? "held" : "unused",
                 when);
  return 1;
}

// What holds a pager-backed pageset: handles other than the pager's own, including one in an unread
// message, and reservations that still show it. See kSignalUnused in object.h.
int checkHolds() {
  int failures = 0;

  PortHandle port;
  PagerHandle pager;
  PagesetHandle owner;
  if ((base::portCreate(&port) != SystemCallError::kSuccess) ||
      (base::pagerCreate(port, &pager) != SystemCallError::kSuccess) ||
      (base::pagerCreatePageset(pager, 2, 2 * kPageSize, &owner) != SystemCallError::kSuccess)) {
    return report("a pager-backed pageset could not be created");
  }

  ObjectInfo info;
  if (!describe(owner, info) ||
      !hasRights(info.rights.as<PagesetRights>(), PagesetRights::kPager)) {
    failures += report("a pager's handle lacked kPager");
  }
  failures += expectUnused(owner, true, "when created");

  // The pager's rights duplicated whole are still the pager's.
  PagesetHandle same;
  failures += expect(base::handleDuplicate(owner, kSameRights, &same), SystemCallError::kSuccess,
                     "duplicating a pager's handle");
  failures += expectUnused(owner, true, "with a second handle of the pager's");
  base::handleClose(same);

  constexpr auto kClient = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                           PagesetRights::kObserve | PagesetRights::kRead;
  PagesetHandle client;
  failures += expect(base::handleDuplicate(owner, HandleRights(kClient), &client),
                     SystemCallError::kSuccess, "giving out a pager-backed pageset");
  failures += expectUnused(owner, false, "with a client's handle");

  // A watch reports the last holder going.
  constexpr uintptr_t kWatch = 0x756e75736564;
  failures += expect(base::objectWaitAsync(owner, port, kWatch, kSignalUnused, kWaitOnce),
                     SystemCallError::kSuccess, "watching for a pageset to be unused");

  // A handle on its way to another holder still holds, until the message carrying it is destroyed
  // unread with its channel.
  ChannelHandle near;
  ChannelHandle far;
  if (base::channelCreate(&near, &far) != SystemCallError::kSuccess) {
    return failures + report("a channel could not be created");
  }
  Handle sent = client;
  failures += expect(base::channelWrite(near, "x", 1, &sent, 1), SystemCallError::kSuccess,
                     "sending a pageset");
  failures += expectUnused(owner, false, "with its handle in a message");
  base::handleClose(near);
  base::handleClose(far);
  failures += expectUnused(owner, true, "once its handle's message was destroyed");

  PortPacket packet;
  size_t count = 1;
  if ((base::portWait(port, &packet, &count, 0) != SystemCallError::kSuccess) || (count != 1) ||
      (packet.key != kWatch) || !(packet.signal.trigger & kSignalUnused)) {
    failures += report("a watch was not told its pageset was unused");
  }

  // A mapping holds after the handle it was made through is closed, until the last span showing the
  // pageset is freed, though the reservation remains.
  failures += expect(base::handleDuplicate(owner, HandleRights(kClient), &client),
                     SystemCallError::kSuccess, "giving out a pager-backed pageset again");

  uintptr_t start = 0;
  VmarHandle vmar;
  if (base::vmarReserve(kCurrentAddressSpace, 8 * kPageSize, 0, &start, &vmar) !=
      SystemCallError::kSuccess) {
    return failures + report("a reservation could not be made");
  }

  auto mapAt = [&](uintptr_t at, size_t offset) {
    VmarMapRequest request{};
    request.vmar = vmar;
    request.requestedStart = at;
    request.size = kPageSize;
    request.protection = MemoryPermissions::kRead;
    request.maximumProtection = MemoryPermissions::kRead;
    request.cache = MemoryCache::kWriteBack;
    request.pageset = client;
    request.pagesetOffset = offset;
    uintptr_t placed = 0;
    return base::vmarMap(&request, &placed);
  };

  failures += expect(mapAt(start, 0), SystemCallError::kSuccess, "mapping a pageset");
  failures += expect(mapAt(start + 4 * kPageSize, kPageSize), SystemCallError::kSuccess,
                     "mapping a pageset a second time");
  base::handleClose(client);
  failures += expectUnused(owner, false, "while mapped");

  failures += expect(base::vmarFree(vmar, start, kPageSize), SystemCallError::kSuccess,
                     "unmapping one of two spans");
  failures += expectUnused(owner, false, "while one span still showed it");
  failures += expect(base::vmarFree(vmar, start + 4 * kPageSize, kPageSize),
                     SystemCallError::kSuccess, "unmapping the other span");
  failures += expectUnused(owner, true, "once no span showed it");

  // A reservation that still shows it when closed holds until then.
  failures += expect(base::handleDuplicate(owner, HandleRights(kClient), &client),
                     SystemCallError::kSuccess, "giving out a pager-backed pageset to map");
  failures += expect(mapAt(start, 0), SystemCallError::kSuccess, "mapping a pageset again");
  base::handleClose(client);
  failures += expectUnused(owner, false, "while mapped again");
  base::handleClose(vmar);
  failures += expectUnused(owner, true, "once its reservation was closed");

  // Replacing the pager's handle with one without kPager makes it a holder like any other.
  PagesetHandle replaced;
  failures += expect(base::handleReplace(owner, HandleRights(kClient), &replaced),
                     SystemCallError::kSuccess, "replacing a pager's handle");
  failures += expectUnused(replaced, false, "through a handle replaced without kPager");

  base::handleClose(replaced);
  base::handleClose(pager);
  base::handleClose(port);
  return failures;
}
} // namespace

int testHandleInfo() {
  int failures = 0;
  failures += checkPageset();
  failures += checkSources();
  failures += checkIdentity();
  failures += checkReplace();
  failures += checkHolds();
  failures += checkNamedNothing();
  failures += checkManyHandles();
  return failures;
}
} // namespace desktop
