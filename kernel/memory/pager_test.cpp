/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Userspace pager self test
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/pager.h>
#include <kernel/port.h>

#ifdef DBG
namespace desktop::kernel {
namespace {
constexpr uintptr_t kKey = 0x7061676572;
constexpr size_t kPagerPageSize = kPageSize;

uint64_t freePages() {
  uint64_t total = 0;
  for (size_t i = 0; i < RegionCount; ++i) {
    total += Regions[i].freePages;
  }

  return total;
}

void expect(bool condition, const char *message) {
  if (!condition) {
    panic(message);
  }
}

// Whether a request has been answered: its waiters wake, and later ones do not wait.
bool finished(const PagerRequestRef &request) { return request->signals() & kSignalReady; }
} // namespace

void pagerSelfTest() {
  auto port = Port::create();
  auto pager = Pager::create(port);
  auto target = Pageset::createPaged(pager->state(), kKey, 4 * kPagerPageSize);
  target->publish();

  // One fault claims as much of the run as it can, here all of it (the pageset is smaller than
  // kFaultRun), so a second fault anywhere in it waits on the same request.
  auto first = target->fault(0, false, true);
  auto again = target->fault(0, false, true);
  auto ahead = target->fault(3 * kPagerPageSize, false, true);
  expect((first.kind == PagesetFault::Kind::kWait) && first.request &&
             (again.request == first.request) && (ahead.request == first.request),
         "A pager did not coalesce two faults on one run");

  first.request->announce();
  Port::Delivery delivery{};
  port->take(&delivery, 1);
  expect((delivery.packet.type == PortPacket::Type::kPager) && (delivery.packet.key == kKey) &&
             (delivery.packet.pager.command == PagerCommand::kRead) &&
             (delivery.packet.pager.offset == 0) &&
             (delivery.packet.pager.length == 4 * kPagerPageSize),
         "A pager read packet did not describe its run");

  auto source = Pageset::createAnonymous(2 * kPagerPageSize);
  source->allocate(0, 2 * kPagerPageSize);
  auto sourcePage = source->fault(0, false);
  expect(sourcePage.kind == PagesetFault::Kind::kReady,
         "An allocated pager source did not produce a page");
  *static_cast<uint8_t *>(physicalAddressToVirtual(sourcePage.physical)) = 0xa7;

  target->supply(0, *source, 0, 2 * kPagerPageSize);

  // The frame was moved, not copied: the source offset is still claimed, but now produces a zero
  // page.
  auto emptied = source->fault(0, false);
  expect((emptied.kind == PagesetFault::Kind::kReady) &&
             (emptied.physical != sourcePage.physical) &&
             !*static_cast<uint8_t *>(physicalAddressToVirtual(emptied.physical)),
         "Supplying a page left it in the source it came from");

  auto supplied = target->fault(0, false);
  auto prefetched = target->fault(kPagerPageSize, false);
  expect((supplied.kind == PagesetFault::Kind::kReady) &&
             (prefetched.kind == PagesetFault::Kind::kReady) &&
             (*static_cast<uint8_t *>(physicalAddressToVirtual(supplied.physical)) == 0xa7),
         "A pager did not install supplied and prefetched pages");

  // Answering part of a run leaves the rest waiting on the same request, as when a pager supplies
  // less than asked.
  auto waitingStill = target->fault(3 * kPagerPageSize, false, true);
  expect((waitingStill.kind == PagesetFault::Kind::kWait) &&
             (waitingStill.request == first.request),
         "Supplying part of a run stopped the rest of it waiting on the request");

  // A failure answers the request for its page alone, and is not kept on the page, which the pager
  // is asked for again.
  target->fail(2 * kPagerPageSize, kPagerPageSize, SystemCallError::kUnexpected);
  expect((first.request->error(2 * kPagerPageSize) == SystemCallError::kUnexpected) &&
             (first.request->error(0) == SystemCallError::kSuccess) &&
             (first.request->error(3 * kPagerPageSize) == SystemCallError::kSuccess) &&
             !finished(first.request),
         "A failed page did not answer the request for that page alone");
  auto failed = target->fault(2 * kPagerPageSize, false, false);
  expect((failed.kind == PagesetFault::Kind::kWait) && !failed.request,
         "A failed page did not go back to being one the pager is asked for");

  // Supplying over pages already there, as a prefetch does over pages faults had first, installs
  // only the missing ones: the present ones keep their frames, and their source pages stay where
  // they were.
  auto overlap = Pageset::createAnonymous(4 * kPagerPageSize);
  overlap->allocate(0, 4 * kPagerPageSize);
  auto overlapFirst = overlap->fault(0, false);
  auto overlapLast = overlap->fault(3 * kPagerPageSize, false);
  *static_cast<uint8_t *>(physicalAddressToVirtual(overlapFirst.physical)) = 0x5c;
  *static_cast<uint8_t *>(physicalAddressToVirtual(overlapLast.physical)) = 0x3e;
  target->supply(0, *overlap, 0, 4 * kPagerPageSize);

  auto overlapKept = target->fault(0, false);
  auto overlapFilled = target->fault(3 * kPagerPageSize, false);
  auto untaken = overlap->fault(0, false);
  expect((overlapKept.kind == PagesetFault::Kind::kReady) &&
             (overlapKept.physical == supplied.physical) &&
             (target->fault(2 * kPagerPageSize, false).kind == PagesetFault::Kind::kReady) &&
             (overlapFilled.kind == PagesetFault::Kind::kReady) &&
             (*static_cast<uint8_t *>(physicalAddressToVirtual(overlapFilled.physical)) == 0x3e) &&
             finished(first.request) && (untaken.physical == overlapFirst.physical),
         "Supplying over present pages did not install only the missing ones");

  // Claiming pages of a paged pageset always succeeds: every offset exists from creation, so
  // pagesetAlloc has nothing to do.
  target->allocate(0, 4 * kPagerPageSize);

  // Each failure reaches whoever waits on the request, and the next access makes another.
  constexpr SystemCallError kErrors[] = {SystemCallError::kNotFound, SystemCallError::kNoMemory,
                                         SystemCallError::kTimedOut, SystemCallError::kCanceled};
  auto errors = Pageset::createPaged(pager->state(), kKey + 2, 4 * kPagerPageSize);
  PagerRequestRef before;
  for (auto error : kErrors) {
    auto waiting = errors->fault(0, false, true);
    expect((waiting.kind == PagesetFault::Kind::kWait) && waiting.request &&
               (waiting.request != before),
           "A page that failed was not asked for again");
    errors->fail(0, 4 * kPagerPageSize, error);
    expect(finished(waiting.request) && (waiting.request->error(0) == error) &&
               (waiting.request->error(3 * kPagerPageSize) == error),
           "A failure did not reach the request it answered");
    before = waiting.request;
  }

  // A pager that answers part of a run and gives up the rest, as a file system does past a block it
  // cannot read: the request finishes with no error for the pages given up, which are asked for
  // again.
  auto partly = errors->fault(0, false, true);
  errors->fail(0, kPagerPageSize, SystemCallError::kUnexpected);
  errors->releaseRequested(0, 4 * kPagerPageSize);
  auto asksAgain = errors->fault(kPagerPageSize, false, true);
  expect(partly.request && finished(partly.request) &&
             (partly.request->error(0) == SystemCallError::kUnexpected) &&
             (partly.request->error(kPagerPageSize) == SystemCallError::kSuccess) &&
             (asksAgain.kind == PagesetFault::Kind::kWait) && asksAgain.request &&
             (asksAgain.request != partly.request),
         "Giving up part of a run did not leave its pages to be asked for again");
  errors->releaseRequested(0, 4 * kPagerPageSize);

  // A window around a fault, as an image mapping asks for, names the page that faulted.
  auto around = errors->fault(2 * kPagerPageSize, false, true, 4);
  expect(around.request && (around.request->packet().pager.offset == 0) &&
             (around.request->packet().pager.length == 4 * kPagerPageSize) &&
             (around.request->packet().pager.fault == 2 * kPagerPageSize),
         "A request for the window around a fault did not name the page that faulted");
  errors->releaseRequested(0, 4 * kPagerPageSize);

  expect(target->detach(true), "A pager-backed pageset could not be detached");
  port->take(&delivery, 1);
  expect((delivery.packet.type == PortPacket::Type::kPager) && (delivery.packet.key == kKey) &&
             (delivery.packet.pager.command == PagerCommand::kComplete),
         "A detached pageset did not produce its completion packet");

  // Reclaiming a page. A pager-backed page can be dropped because it can be requested again; the
  // proof it was dropped is that its offset now waits on the pager instead of holding the page.
  auto reclaimable = Pageset::createPaged(pager->state(), kKey + 3, 2 * kPagerPageSize);
  auto filling = Pageset::createAnonymous(2 * kPagerPageSize);
  filling->allocate(0, 2 * kPagerPageSize);

  auto filled = filling->fault(0, false);
  expect(filled.kind == PagesetFault::Kind::kReady, "A source page was not produced");
  *static_cast<uint8_t *>(physicalAddressToVirtual(filled.physical)) = 0xb3;

  reclaimable->supply(0, *filling, 0, 2 * kPagerPageSize);

  auto freeBefore = freePages();
  expect(reclaimable->reclaimSome(1) == 1, "A supplied page could not be given back");
  expect(freePages() == freeBefore + 1, "Giving a page back did not free it");

  // Faulting the reclaimed page produces a request, not a page: the pager can supply it again.
  auto refetched = reclaimable->fault(0, false, true);
  expect((refetched.kind == PagesetFault::Kind::kWait) && refetched.request,
         "A reclaimed page did not go back to being one the pager is asked for");
  refetched.request->finish();

  // A pageset with nothing reclaimable reports so.
  expect(!Pageset::createAnonymous(kPagerPageSize)->reclaimSome(1),
         "Anonymous memory offered a page it could never produce again");

  // Writing. A present page is not yet writable: the first write asks the pager where the data will
  // go, and until it answers the writer waits but readers do not.
  constexpr size_t kWritten = 4;
  auto written = Pageset::createPaged(pager->state(), kKey + 4, kWritten * kPagerPageSize);
  auto contents = Pageset::createAnonymous(kWritten * kPagerPageSize);
  contents->allocate(0, kWritten * kPagerPageSize);
  written->supply(0, *contents, 0, kWritten * kPagerPageSize);

  auto reading = written->fault(0, false, true);
  expect((reading.kind == PagesetFault::Kind::kReady) && !reading.writable,
         "A supplied page arrived writable rather than read only");

  auto writing = written->fault(0, true, true);
  auto alongside = written->fault(2 * kPagerPageSize, true, true);
  expect((writing.kind == PagesetFault::Kind::kWait) && writing.request &&
             (alongside.request == writing.request),
         "A first write did not make one request covering the run it found");

  // Readers are not held up, since the page is present throughout.
  auto readingStill = written->fault(kPagerPageSize, false, true);
  expect((readingStill.kind == PagesetFault::Kind::kReady) && !readingStill.writable,
         "A write request stopped a reader that had a page to read");

  writing.request->announce();
  port->take(&delivery, 1);
  expect((delivery.packet.type == PortPacket::Type::kPager) && (delivery.packet.key == kKey + 4) &&
             (delivery.packet.pager.command == PagerCommand::kWrite) &&
             (delivery.packet.pager.offset == 0) &&
             (delivery.packet.pager.length == kWritten * kPagerPageSize),
         "A pager write packet did not describe its run");

  // Counted as each page's flag changes. No file system runs yet, so nothing else counts.
  auto dirtyBefore = dirtyPageCount();
  written->allowWrites(0, kWritten * kPagerPageSize);
  expect(dirtyPageCount() == dirtyBefore, "Pages granted a write counted as dirty before one");
  auto allowed = written->fault(0, true, true);
  expect(dirtyPageCount() == dirtyBefore + 1, "A page written was not counted as dirty");
  expect((allowed.kind == PagesetFault::Kind::kReady) && allowed.writable &&
             (allowed.physical == reading.physical),
         "Allowing writes did not make the page it was asked about writable");

  // A page granted a write but never written is not dirty.
  auto granted = written->fault(kPagerPageSize, false, true);
  expect((granted.kind == PagesetFault::Kind::kReady) && !granted.writable,
         "A page that was granted a write but never written reported itself written");

  *static_cast<uint8_t *>(physicalAddressToVirtual(allowed.physical)) = 0xc5;

  // Dirty pages cannot be reclaimed, since the kernel has nowhere to send them, but the clean pages
  // next to them can. So the sweep chooses page by page rather than skipping the whole pageset.
  expect(written->reclaimSome(kWritten) == kWritten - 1,
         "The sweep did not give back the pages the volume already holds");

  auto survived = written->fault(0, false);
  expect((survived.kind == PagesetFault::Kind::kReady) && (survived.physical == allowed.physical) &&
             (*static_cast<uint8_t *>(physicalAddressToVirtual(survived.physical)) == 0xc5),
         "The sweep took a page the volume does not yet hold");

  auto collected = Pageset::createAnonymous(kWritten * kPagerPageSize);
  collected->allocate(0, kWritten * kPagerPageSize);
  uint64_t dirty = 0;
  written->collect(0, *collected, 0, kWritten * kPagerPageSize, dirty);
  expect(dirty == 1, "Collecting did not report exactly the page that was written");
  expect(dirtyPageCount() == dirtyBefore, "A page collected was still counted as dirty");

  auto copy = collected->fault(0, false);
  expect((copy.kind == PagesetFault::Kind::kReady) &&
             (*static_cast<uint8_t *>(physicalAddressToVirtual(copy.physical)) == 0xc5),
         "Collecting did not copy what was written");

  // Clean and unbacked again, so the next write asks again. This keeps the pager's outstanding
  // grants equal to the set of possibly dirty pages.
  auto asking = written->fault(0, true, true);
  expect((asking.kind == PagesetFault::Kind::kWait) && asking.request,
         "A collected page did not go back to asking before it may be written");
  asking.request->announce();
  port->take(&delivery, 1);

  // A refusal applies to that one request, not to the page.
  written->refuseWrites(0, kPagerPageSize, SystemCallError::kNoMemory);
  expect(asking.request->error(0) == SystemCallError::kNoMemory,
         "A refused write did not carry its reason on the request");

  auto askingAgain = written->fault(0, true, true);
  expect((askingAgain.kind == PagesetFault::Kind::kWait) && askingAgain.request &&
             (askingAgain.request != asking.request),
         "A refusal was remembered by the page rather than by the request that was refused");
  askingAgain.request->finish();

  // Withdrawing grants sends a clean page's next write back to the pager, as collecting does, for
  // a pager that stops recording a grant. A dirty page keeps its grant until it is collected.
  auto withdrawn = Pageset::createPaged(pager->state(), kKey + 6, 2 * kPagerPageSize);
  auto withdrawnContents = Pageset::createAnonymous(2 * kPagerPageSize);
  withdrawnContents->allocate(0, 2 * kPagerPageSize);
  withdrawn->supply(0, *withdrawnContents, 0, 2 * kPagerPageSize);
  withdrawn->allowWrites(0, 2 * kPagerPageSize);
  auto dirtied = withdrawn->fault(0, true, true);
  withdrawn->revokeWrites(0, 2 * kPagerPageSize);
  auto stillDirty = withdrawn->fault(0, true, true);
  auto revoked = withdrawn->fault(kPagerPageSize, true, true);
  expect((dirtied.kind == PagesetFault::Kind::kReady) && dirtied.writable &&
             (stillDirty.kind == PagesetFault::Kind::kReady) && stillDirty.writable &&
             (revoked.kind == PagesetFault::Kind::kWait) && revoked.request,
         "Revoking grants did not send a clean page back to the pager and leave a dirty one");
  if (revoked.request) {
    revoked.request->finish();
  }

  // A collection that cannot copy a page says what it copied before it, and leaves that page dirty:
  // one marked clean without a copy would never reach the pager.
  auto halfway = Pageset::createPaged(pager->state(), kKey + 8, 2 * kPagerPageSize);
  auto halfwayContents = Pageset::createAnonymous(2 * kPagerPageSize);
  halfwayContents->allocate(0, 2 * kPagerPageSize);
  halfway->supply(0, *halfwayContents, 0, 2 * kPagerPageSize);
  halfway->allowWrites(0, 2 * kPagerPageSize);
  halfway->fault(0, true, true);
  halfway->fault(kPagerPageSize, true, true);
  auto small = Pageset::createAnonymous(2 * kPagerPageSize);
  small->allocate(0, kPagerPageSize);
  auto refused = false;
  try {
    halfway->collect(0, *small, 0, 2 * kPagerPageSize, dirty);
  } catch (const NotFoundException &) {
    refused = true;
  }
  expect(refused && (dirty == 1), "A collection that failed did not say what it had copied");
  small->allocate(kPagerPageSize, kPagerPageSize);
  halfway->collect(0, *small, 0, 2 * kPagerPageSize, dirty);
  expect(dirty == 2, "A page that was not copied was taken for clean");

  // Dirty pages let go of, one at a time and with their pageset, are no longer counted.
  auto dropped = Pageset::createPaged(pager->state(), kKey + 9, 3 * kPagerPageSize);
  auto droppedContents = Pageset::createAnonymous(3 * kPagerPageSize);
  droppedContents->allocate(0, 3 * kPagerPageSize);
  dropped->supply(0, *droppedContents, 0, 3 * kPagerPageSize);
  dropped->allowWrites(0, 3 * kPagerPageSize);
  dirtyBefore = dirtyPageCount();
  for (size_t page = 0; page < 3; ++page) {
    dropped->fault(page * kPagerPageSize, true, true);
  }
  auto counted = dirtyPageCount() - dirtyBefore;
  dropped->discard(0, kPagerPageSize);
  auto left = dirtyPageCount() - dirtyBefore;
  dropped = PagesetRef();
  expect((counted == 3) && (left == 2) && (dirtyPageCount() == dirtyBefore),
         "Dirty pages dropped were still counted");

  // Overlapping requests. One answered for part of its run stays outstanding for the rest, and a
  // page it was answered for can lose its grant again (revoked here, as a volume does when a file
  // grows past a page its old end shared), so the next write claims that page in a request of its
  // own. Each finishes once its own pages are answered, in either order.
  auto overlapping = Pageset::createPaged(pager->state(), kKey + 7, 2 * kPagerPageSize);
  auto overlappingContents = Pageset::createAnonymous(2 * kPagerPageSize);
  overlappingContents->allocate(0, 2 * kPagerPageSize);
  overlapping->supply(0, *overlappingContents, 0, 2 * kPagerPageSize);

  auto older = overlapping->fault(0, true, true);
  overlapping->allowWrites(0, kPagerPageSize);
  overlapping->revokeWrites(0, kPagerPageSize);
  auto newer = overlapping->fault(0, true, true);
  expect(older.request && newer.request && (newer.request != older.request) &&
             !finished(older.request),
         "A page claimed again did not wait on the request that claimed it");

  overlapping->allowWrites(0, kPagerPageSize);
  expect(finished(newer.request) && !finished(older.request),
         "Answering a page claimed again did not finish the request that claimed it");
  overlapping->allowWrites(kPagerPageSize, kPagerPageSize);
  expect(finished(older.request), "An overlapped request was not finished by its last page");

  // The other order: the older request's last page is answered while the newer still waits.
  overlapping->revokeWrites(0, 2 * kPagerPageSize);
  auto firstAsked = overlapping->fault(0, true, true);
  overlapping->allowWrites(0, kPagerPageSize);
  overlapping->revokeWrites(0, kPagerPageSize);
  auto secondAsked = overlapping->fault(0, true, true);
  overlapping->allowWrites(kPagerPageSize, kPagerPageSize);
  overlapping->allowWrites(0, kPagerPageSize);
  expect(firstAsked.request && secondAsked.request && finished(firstAsked.request) &&
             finished(secondAsked.request),
         "Overlapping requests answered out of order were not both finished");

  // Growing, as for a file that grew. Existing pages stay where they were, and new ones have not
  // been requested from the pager.
  auto grown = Pageset::createPaged(pager->state(), kKey + 5, kPagerPageSize);
  auto grownContents = Pageset::createAnonymous(kPagerPageSize);
  grownContents->allocate(0, kPagerPageSize);
  grown->supply(0, *grownContents, 0, kPagerPageSize);

  auto held = grown->fault(0, false);
  grown->resize(3 * kPagerPageSize);
  expect(grown->getSize() == 3 * kPagerPageSize, "Growing a pageset did not change its extent");

  auto kept = grown->fault(0, false);
  expect((kept.kind == PagesetFault::Kind::kReady) && (kept.physical == held.physical),
         "Growing a pageset moved a page that was already in it");

  auto fresh = grown->fault(2 * kPagerPageSize, false, true);
  expect((fresh.kind == PagesetFault::Kind::kWait) && fresh.request,
         "A page a pageset grew into was not one the pager is asked for");
  fresh.request->finish();

  // A pageset far larger than memory costs only what has arrived. The run a fault at the far end
  // asks for stops at the end, and once reclaim takes the page back the slot table holds nothing
  // again; the sweep finds that page without walking 2^34 slots.
  constexpr size_t kHuge = size_t{1} << 46;
  auto huge = Pageset::createPaged(pager->state(), kKey + 7, kHuge);
  auto far = kHuge - kPagerPageSize;
  auto asked = huge->fault(far, false, true);
  expect((asked.kind == PagesetFault::Kind::kWait) && asked.request &&
             (asked.request->offset() == far) && (asked.request->length() == kPagerPageSize),
         "A fault at the end of a large paged pageset asked for the wrong run");

  auto hugeContents = Pageset::createAnonymous(kPagerPageSize);
  hugeContents->allocate(0, kPagerPageSize);
  huge->supply(far, *hugeContents, 0, kPagerPageSize);
  auto nodes = huge->tablePages();
  expect((huge->fault(far, false).kind == PagesetFault::Kind::kReady) && nodes &&
             (nodes <= SlotTable::kMaxHeight),
         "A page supplied at the end of a large paged pageset was not held by a path to it");

  expect((huge->reclaimSome(1) == 1) && !huge->tablePages(),
         "Reclaiming the only page of a large paged pageset left its slot table behind");

  // Failing a range nothing has asked for changes nothing, and costs no table.
  huge->fail(0, far, SystemCallError::kNotFound);
  expect((huge->fault(0, false, false).kind == PagesetFault::Kind::kWait) && !huge->tablePages(),
         "Failing pages nothing asked for changed them or built a slot table");

  auto second = Pageset::createPaged(pager->state(), kKey + 1, kPagerPageSize);
  auto waiting = second->fault(0, false, true);
  expect(waiting.kind == PagesetFault::Kind::kWait,
         "A second pager-backed pageset did not request its page");
  pager.reset();
  auto canceled = second->fault(0, false, true);
  expect((canceled.kind == PagesetFault::Kind::kFailed) &&
             (canceled.error == SystemCallError::kCanceled) && waiting.request &&
             (waiting.request->error(0) == SystemCallError::kCanceled),
         "Closing the pager did not cancel its outstanding pages");
}
} // namespace desktop::kernel
#endif
