/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Deferred procedure call support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace desktop::kernel {

Dpc::Dpc(DpcFunction function, void *context)
    : m_context(context), m_function(function), m_lock(Irql::kHigh) {}

void Dpc::handler(TrapFrame *frame) {
  auto &DpcLock = currentPcb()->DpcLock;
  auto &DpcQueue = currentPcb()->DpcQueue;

  DpcLock.acquire();
  while (!DpcQueue.empty()) {
    auto &dpc = DpcQueue.front();
    {
      Lock::Region lock(dpc.m_lock);
      DpcQueue.pop_front();
    }

    DpcLock.release();
    dpc.m_function(dpc.m_context);
    DpcLock.acquire();
  }

  DpcLock.release();
}

bool Dpc::queue(int number) {
  Lock::Region queueLock(pcb(number)->DpcLock);
  Lock::Region dpcLock(m_lock);

  if (is_linked()) {
    return false;
  }

  pcb(number)->DpcQueue.push_front(*this);
  sendIpi(kDpcVector, pcb(number)->ApicId);
  return true;
}
} // namespace desktop::kernel
