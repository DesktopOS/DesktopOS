/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
} // namespace

void pagerSelfTest() {
  auto port = Port::create();
  auto pager = Pager::create(port);
  auto target = Pageset::createPaged(pager->state(), kKey, 4 * kPagerPageSize);
  target->publish();

  // One fault claims the run it can, which for a pageset smaller than kFaultRun is all of it -- so
  // a second fault anywhere in it waits on the same request rather than asking again.
  auto first = target->fault(0, true);
  auto again = target->fault(0, true);
  auto ahead = target->fault(3 * kPagerPageSize, true);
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
  auto sourcePage = source->fault(0);
  expect(sourcePage.kind == PagesetFault::Kind::kReady,
         "An allocated pager source did not produce a page");
  *static_cast<uint8_t *>(physicalAddressToVirtual(sourcePage.physical)) = 0xa7;

  target->supply(0, *source, 0, 2 * kPagerPageSize);

  // The frame moved rather than being copied, so the source has lost it: the offset is still
  // claimed and what is behind it now is a page of zeroes it will produce when something asks.
  auto emptied = source->fault(0);
  expect((emptied.kind == PagesetFault::Kind::kReady) &&
             (emptied.physical != sourcePage.physical) &&
             !*static_cast<uint8_t *>(physicalAddressToVirtual(emptied.physical)),
         "Supplying a page left it in the source it came from");

  auto supplied = target->fault(0);
  auto prefetched = target->fault(kPagerPageSize);
  expect((supplied.kind == PagesetFault::Kind::kReady) &&
             (prefetched.kind == PagesetFault::Kind::kReady) &&
             (*static_cast<uint8_t *>(physicalAddressToVirtual(supplied.physical)) == 0xa7),
         "A pager did not install supplied and prefetched pages");

  // Part of the run answered leaves the rest of it waiting on the same request, which is what a
  // pager that supplies less than it was asked for produces.
  auto waitingStill = target->fault(3 * kPagerPageSize, true);
  expect((waitingStill.kind == PagesetFault::Kind::kWait) &&
             (waitingStill.request == first.request),
         "Supplying part of a run stopped the rest of it waiting on the request");

  target->fail(2 * kPagerPageSize, kPagerPageSize, SystemCallError::kUnexpected);
  auto failed = target->fault(2 * kPagerPageSize);
  expect((failed.kind == PagesetFault::Kind::kFailed) &&
             (failed.error == SystemCallError::kUnexpected),
         "A pager did not retain a permanent page failure");

  // Claiming pages of one of these costs nothing and cannot fail. Every offset is part of it from
  // the moment it exists, so there is no state pagesetAlloc has to be able to produce -- which is
  // why this used to throw and now simply agrees.
  target->allocate(0, 4 * kPagerPageSize);

  // Every error pagerFailPages accepts has to survive being folded into a slot, which is the whole
  // of what a permanently failed page remembers now that a slot is eight bytes rather than
  // thirty-two.
  constexpr SystemCallError kErrors[] = {SystemCallError::kNotFound, SystemCallError::kNoMemory,
                                         SystemCallError::kTimedOut, SystemCallError::kCanceled};
  constexpr size_t kErrorCount = sizeof(kErrors) / sizeof(kErrors[0]);

  auto errors = Pageset::createPaged(pager->state(), kKey + 2, kErrorCount * kPagerPageSize);
  for (size_t index = 0; index < kErrorCount; ++index) {
    errors->fail(index * kPagerPageSize, kPagerPageSize, kErrors[index]);

    auto answer = errors->fault(index * kPagerPageSize);
    expect((answer.kind == PagesetFault::Kind::kFailed) && (answer.error == kErrors[index]),
           "A permanently failed page did not remember what failed it");
  }

  expect(target->detach(true), "A pager-backed pageset could not be detached");
  port->take(&delivery, 1);
  expect((delivery.packet.type == PortPacket::Type::kPager) && (delivery.packet.key == kKey) &&
             (delivery.packet.pager.command == PagerCommand::kComplete),
         "A detached pageset did not produce its completion packet");

  // Giving a page back. A pager-backed page can be dropped because it can be asked for again, and
  // what says it really went is that the offset is waiting on the pager once more rather than
  // holding what it held.
  auto reclaimable = Pageset::createPaged(pager->state(), kKey + 3, 2 * kPagerPageSize);
  auto filling = Pageset::createAnonymous(2 * kPagerPageSize);
  filling->allocate(0, 2 * kPagerPageSize);

  auto filled = filling->fault(0);
  expect(filled.kind == PagesetFault::Kind::kReady, "A source page was not produced");
  *static_cast<uint8_t *>(physicalAddressToVirtual(filled.physical)) = 0xb3;

  reclaimable->supply(0, *filling, 0, 2 * kPagerPageSize);

  auto before = freePages();
  expect(reclaimable->reclaimSome(1) == 1, "A supplied page could not be given back");
  expect(freePages() == before + 1, "Giving a page back did not free it");

  // The page it took, asked for again -- which is a request rather than a page, and is the whole
  // point: what was dropped is something the pager can produce a second time.
  auto refetched = reclaimable->fault(0, true);
  expect((refetched.kind == PagesetFault::Kind::kWait) && refetched.request,
         "A reclaimed page did not go back to being one the pager is asked for");
  refetched.request->finish();

  // And a pageset with nothing to give back says so rather than working at it.
  expect(!Pageset::createAnonymous(kPagerPageSize)->reclaimSome(1),
         "Anonymous memory offered a page it could never produce again");

  auto second = Pageset::createPaged(pager->state(), kKey + 1, kPagerPageSize);
  auto waiting = second->fault(0, true);
  expect(waiting.kind == PagesetFault::Kind::kWait,
         "A second pager-backed pageset did not request its page");
  pager.reset();
  auto canceled = second->fault(0, true);
  expect((canceled.kind == PagesetFault::Kind::kFailed) &&
             (canceled.error == SystemCallError::kCanceled),
         "Closing the pager did not cancel its outstanding pages");
}
} // namespace desktop::kernel
#endif
