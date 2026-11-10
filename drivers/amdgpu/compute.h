/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU compute queue
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"
#include "ring.h"

#include <array>
#include <cstdint>
#include <functional>

namespace desktop::amdgpu {

// One MEC queue, set up as gfx_v9_0.c sets up its kernel interface queue: the MQD built by
// gfx_v9_0_mqd_init and the HQD's registers programmed directly by gfx_v9_0_kiq_init_register, so
// no other queue has to map it. The MQD is read in VMID 0; the ring, the writeback page, the
// end-of-pipe buffer and fences are addressed in the queue's own VMID, 0 or a process's. The CP
// learns of new packets from a doorbell, as amdgpu requires for compute queues, or, once
// enablePolling is called, by polling the write pointer in memory.
class ComputeQueue final : public CommandRing {
public:
  struct Memory {
    // The ring, a power-of-two number of bytes between 1 KB and 512 KB.
    CarveOutRange ring;
    // Where the CP reports the read pointer and polls the write pointer, and fences land.
    CarveOutRange writeback;
    // The MQD, at least kMqdSize bytes.
    CarveOutRange mqd;
    // The queue's end-of-pipe buffer, kEopSize bytes.
    CarveOutRange eop;
  };

  // v9_mqd_allocation: the 512-dword MQD, then the write pointer poll and read pointer report
  // words amdgpu keeps beside it, and the dynamic CU and RB masks.
  static constexpr size_t kMqdSize = 0x810;
  // GFX9_MEC_HPD_SIZE.
  static constexpr size_t kEopSize = 4096;

  // `me` is 1 for the first MEC; `doorbell` is the queue's doorbell in the mapped doorbell BAR, and
  // `doorbellIndex` its offset there in dwords. The GPU addresses of `memory`'s ring, writeback and
  // end-of-pipe buffer are in `vmid`'s address space; the MQD's is in VMID 0's.
  ComputeQueue(const Mmio &mmio, const Memory &memory, uint32_t me, uint32_t pipe, uint32_t queue,
               uint32_t vmid, volatile uint8_t *doorbell, uint32_t doorbellIndex)
      : mmio_(mmio), memory_(memory), me_(me), pipe_(pipe), queue_(queue), vmid_(vmid),
        doorbell_(doorbell), doorbellIndex_(doorbellIndex) {}

  // Turns the doorbell aperture on, as nbio_v7_0_enable_doorbell_aperture does, builds the MQD and
  // programs and activates the HQD.
  void start();

  // gfx_v9_0_kiq_fini_register: the HQD dequeued, or made inactive by hand if its MEC does not
  // dequeue it in time, as after a fault stops the MEC, then its registers put back (forget), so a
  // MEC started again does not go back to it. start() begins it again from empty.
  void stop();

  // Writes back every HQD register as the first start() found it, which the HQD had from power-on,
  // less CP_HQD_ACTIVE and CP_HQD_DEQUEUE_REQUEST. amdgpu's register start writes only the queue's
  // setup, and neither a dequeue nor GRBM_SOFT_RESET clears the rest: the end-of-pipe queue's
  // pointers, the indirect buffer's state, errors and status. Left from a queue that faulted, they
  // had a MEC started again write in the faulted queue's VMID. Only for an inactive queue.
  void forget();

  // Whether the HQD is active. GFXOFF powering the engine off loses a queue programmed through
  // registers, as start() programs this one: amdgpu maps its compute queues through the kernel
  // interface queue, whose firmware restores them.
  bool active() const;

  // The writeback page's pointers and fence, the end-of-pipe buffer around the HQD's pointer into
  // it, and each RELEASE_MEM in the last 256 dwords written to the ring, a line at a time, for a
  // report on a submission whose fence never landed.
  void reportMemory(const std::function<void(const char *line)> &report) const;

  // Each HQD register whose value differs from the one the first start() found, with both.
  void changedSinceBoot(
      const std::function<void(const char *name, uint32_t now, uint32_t boot)> &report) const;

  // Lets the queue's pipe raise end-of-pipe interrupts, and its privileged-register and bad-opcode
  // interrupts, as gfx_v9_0_set_compute_eop_interrupt_state does for its pipe.
  void enableInterrupts();

  // Has the MECs poll every queue's write pointer in memory, in case the doorbell does not reach
  // them.
  void enablePolling();

  // A RELEASE_MEM that writes a fence and raises an end-of-pipe interrupt, as for the graphics
  // ring; on the kernel interface queue, a WRITE_DATA of the fence alone.
  uint32_t signal();
  bool signalled(uint32_t value) const;

  // The same, writing the fence to `address` in the queue's VMID instead.
  uint32_t signalAt(uint64_t address);

  // gfx_v9_0_ring_emit_ib_compute with what amdgpu_ib_schedule puts around it. Only for a queue in
  // VMID 0 that is not the kernel interface queue.
  uint32_t submit(const Submission &submission) override;
  uint32_t completed() const override;

  // Tells the RLC this queue is the kernel interface queue, as gfx_v9_0_kiq_setting does before
  // the queue is started. Its fences are then written with WRITE_DATA and raise no interrupt, as
  // amdgpu's are; a RELEASE_MEM on it never completed on Picasso.
  void makeInterfaceQueue();

  // The ring's IH ring ID: the queue, micro engine and pipe, as gfx_v9_0_eop_irq decodes it.
  uint8_t ringId() const { return static_cast<uint8_t>((queue_ << 4) | (me_ << 2) | pipe_); }

  // The HQD's registers, the MQD's and the writeback's view of the pointers, and the MECs' status.
  struct State {
    uint32_t active = 0;
    uint32_t rptr = 0;
    uint32_t wptr = 0;
    uint32_t doorbellControl = 0;
    uint32_t pqControl = 0;
    uint32_t pqStatus = 0;
    uint32_t pollControl = 0;
    uint32_t writtenBackRptr = 0;
    uint32_t fence = 0;
    uint32_t vmid = 0;
    uint32_t mqdControl = 0;
  };
  State state() const;

  uint64_t writePointer() const override { return wptr_; }
  uint64_t capacity() const override { return memory_.ring.size / 4; }
  uint64_t submissionDwords(size_t buffers) const override { return pm4SubmissionDwords(buffers); }

private:
  void select() const;
  void deselect() const;
  void emit(uint32_t dword);
  // Pads with NOPs to amdgpu's 256-dword alignment, then publishes the write pointer to memory and
  // rings the doorbell, as gfx_v9_0_ring_set_wptr_compute does.
  void commit();

  const Mmio &mmio_;
  Memory memory_;
  uint32_t me_;
  uint32_t pipe_;
  uint32_t queue_;
  uint32_t vmid_;
  volatile uint8_t *doorbell_;
  uint32_t doorbellIndex_;
  // In dwords, from the ring's start; it only grows, and wraps when used as an index.
  uint64_t wptr_ = 0;
  uint32_t fenceValue_ = 0;
  bool interfaceQueue_ = false;

  // The HQD's registers, CP_MQD_BASE_ADDR to CP_HQD_PQ_WPTR_HI, as the first start() found them.
  static constexpr size_t kHqdRegisters = 0x127c - 0x1245 + 1;
  std::array<uint32_t, kHqdRegisters> boot_{};
  bool booted_ = false;
};
} // namespace desktop::amdgpu
