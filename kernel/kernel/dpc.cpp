/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Deferred procedure call support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

namespace desktop::kernel {

Dpc::Dpc(DpcFunction function, void *context)
    : context_(context), function_(function), lock_(Irql::kHigh) {}

void Dpc::handler(TrapFrame *frame) {
  auto &DpcLock = currentPcb()->dpcLock;
  auto &DpcQueue = currentPcb()->dpcQueue;

  auto previous = DpcLock.acquire();
  while (!DpcQueue.empty()) {
    auto &dpc = DpcQueue.front();
    {
      Lock::Region lock(dpc.lock_);
      DpcQueue.pop_front();
    }

    DpcLock.release(previous);
    dpc.function_(dpc.context_);
    previous = DpcLock.acquire();
  }

  DpcLock.release(previous);
}

bool Dpc::queue(int number) {
  Lock::Region queueLock(pcb(number)->dpcLock);
  Lock::Region dpcLock(lock_);

  if (is_linked()) {
    return false;
  }

  pcb(number)->dpcQueue.push_front(*this);
  sendIpi(kDpcVector, pcb(number)->apicId);
  return true;
}
} // namespace desktop::kernel
