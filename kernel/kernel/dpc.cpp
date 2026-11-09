/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Deferred procedure call support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <utility>

namespace desktop::kernel {

Dpc::Dpc(DpcFunction function, void *context) noexcept
    : context_(context), function_(function), lock_("dpc", Irql::kHigh) {}

void Dpc::handler(TrapFrame *frame) {
  auto &DpcLock = currentPcb()->dpcLock;
  auto &DpcQueue = currentPcb()->dpcQueue;

  // A call that never returns is a lockup on an idle processor as on a busy one, so an idle one is
  // checked while they run. Only then: an idle processor is not woken for checks.
  auto woke = lockupWake();

  auto previous = DpcLock.acquire();
  while (!DpcQueue.empty()) {
    auto &dpc = DpcQueue.front();
    {
      Spinlock::Region lock(dpc.lock_);
      DpcQueue.pop_front();
    }

    DpcLock.release(previous);
    auto outer =
        std::exchange(currentPcb()->servicing, reinterpret_cast<const void *>(dpc.function_));
    dpc.function_(dpc.context_);
    currentPcb()->servicing = outer;
    previous = DpcLock.acquire();
  }

  DpcLock.release(previous);
  lockupRest(woke);
}

void runDeferredProcedureCalls() { Dpc::handler(nullptr); }

bool Dpc::queue(int number) {
  Spinlock::Region queueLock(pcb(number)->dpcLock);
  Spinlock::Region dpcLock(lock_);

  if (is_linked()) {
    return false;
  }

  pcb(number)->dpcQueue.push_front(*this);
  invokeDpc(number);
  return true;
}
} // namespace desktop::kernel
