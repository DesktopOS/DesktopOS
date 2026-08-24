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

void expect(bool condition, const char *message) {
  if (!condition) {
    panic(message);
  }
}
} // namespace

void pagerSelfTest() {
  auto port = Port::create();
  auto pager = Pager::create(port);
  auto pageset = PagerPageset::create(pager->state(), kKey, 4 * kPagerPageSize);
  auto target = boost::dynamic_pointer_cast<PagerPageset>(pageset);
  target->publish();

  auto first = target->fault(0, true);
  auto again = target->fault(0, true);
  expect((first.kind == PagesetFault::Kind::kWait) && first.request &&
             (again.request == first.request),
         "A pager did not coalesce two faults on one page");

  first.request->announce();
  Port::Delivery delivery{};
  port->take(&delivery, 1);
  expect((delivery.packet.type == PortPacket::Type::kPager) && (delivery.packet.key == kKey) &&
             (delivery.packet.pager.command == PagerCommand::kRead) &&
             (delivery.packet.pager.offset == 0) &&
             (delivery.packet.pager.length == kPagerPageSize),
         "A pager read packet did not describe its page");

  auto sourceRef = AnonymousPageset::create(2 * kPagerPageSize);
  auto source = boost::dynamic_pointer_cast<AnonymousPageset>(sourceRef);
  source->allocate(0, 2 * kPagerPageSize);
  auto sourcePage = source->fault(0);
  expect(sourcePage.kind == PagesetFault::Kind::kReady,
         "An allocated pager source did not produce a page");
  *static_cast<uint8_t *>(physicalAddressToVirtual(sourcePage.physical)) = 0xa7;

  target->supply(0, *source, 0, 2 * kPagerPageSize);
  auto supplied = target->fault(0);
  auto prefetched = target->fault(kPagerPageSize);
  expect((supplied.kind == PagesetFault::Kind::kReady) &&
             (prefetched.kind == PagesetFault::Kind::kReady) &&
             (*static_cast<uint8_t *>(physicalAddressToVirtual(supplied.physical)) == 0xa7),
         "A pager did not install supplied and prefetched pages");

  target->fail(2 * kPagerPageSize, kPagerPageSize, SystemCallError::kUnexpected);
  auto failed = target->fault(2 * kPagerPageSize);
  expect((failed.kind == PagesetFault::Kind::kFailed) &&
             (failed.error == SystemCallError::kUnexpected),
         "A pager did not retain a permanent page failure");

  expect(target->detach(true), "A pager-backed pageset could not be detached");
  port->take(&delivery, 1);
  expect((delivery.packet.type == PortPacket::Type::kPager) && (delivery.packet.key == kKey) &&
             (delivery.packet.pager.command == PagerCommand::kComplete),
         "A detached pageset did not produce its completion packet");

  auto secondRef = PagerPageset::create(pager->state(), kKey + 1, kPagerPageSize);
  auto second = boost::dynamic_pointer_cast<PagerPageset>(secondRef);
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
