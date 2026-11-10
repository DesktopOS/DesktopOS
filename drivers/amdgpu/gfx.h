/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU graphics engines
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"
#include "ring.h"

#include <cstdint>
#include <optional>
#include <span>

namespace desktop::amdgpu {

// GFX 9.1's graphics engines as gfx_v9_0.c's hw_init starts them after the PSP has loaded their
// firmware: golden settings and constants, then the RLC restarted with its clear-state buffer, CP
// jump table and power-gating parameters, then the CP's graphics ring (CP_RB0) started. The compute
// micro engines run, but amdgpu's kernel interface queue and compute queues are not set up, so they
// have nothing to do. There is no doorbell: the driver moves the write pointer register, and every
// address given to the CP is a GPU address in the carve-out, which the CP reaches through the
// GFXHUB's system aperture.
class Graphics final : public CommandRing {
public:
  struct Memory {
    // The ring, a power-of-two number of bytes between 1 KB and 512 KB.
    CarveOutRange ring;
    // Where the CP writes its read pointer, and where this class's fences land.
    CarveOutRange writeback;
    // The RLC's clear-state buffer, at least clearStateSize bytes.
    CarveOutRange clearState;
    // The CP jump tables the RLC restores after power gating, at least kJumpTableSize bytes.
    CarveOutRange jumpTable;
  };

  // gfx_v9_0_get_csb_size in bytes, and amdgpu's cp_table_size for an APU.
  static size_t clearStateSize();
  static constexpr size_t kJumpTableSize = 2048 + 64 * 1024;

  Graphics(const Mmio &mmio, const Memory &memory) : mmio_(mmio), memory_(memory) {}

  // gfx_v9_0_init_golden_registers and the parts of gfx_v9_0_constants_init the CP needs: the GRBM
  // read timeout and VMID 0's shader memory configuration. Raven2 takes different settings.
  void configure(bool raven2);

  // gfx_v9_0_rlc_resume under PSP loading: stops the RLC, builds and programs the clear-state
  // buffer, turns on its save/restore machine, copies the CE, PFP, ME, MEC and MEC2 jump tables for
  // it, sets the power-gating delays and load balancing amdgpu sets on Raven, and starts it again.
  // Graphics power gating is on once the SMU has handed it to the RLC, so the RLC may need all of
  // it once running. False if the jump tables do not fit.
  bool startRlc(std::span<const std::span<const uint8_t>> jumpTables);

  // gfx_v9_0_cp_resume less the compute queues: halts the CP, sets up CP_RB0, unhalts the CE, PFP
  // and ME, submits the clear state as gfx_v9_0_cp_gfx_start does, then unhalts the MECs. The ring
  // starts empty, on its write pointer register, so after useDoorbell it is called again only with
  // nothing outstanding, and useDoorbell again after it. But once its doorbell (`doorbell` and
  // `index`, as useDoorbell takes them) has been rung since the GPU was powered on, the ring starts
  // on it, as amdgpu's always does: CP_RB_DOORBELL_CONTROL's DOORBELL_HIT then stays set through a
  // reset, and on the laptop the CP afterwards took nothing written to the register.
  void startRing(volatile uint8_t *doorbell, uint32_t index);

  // Whether commits ring the doorbell rather than write the register.
  bool onDoorbell() const { return doorbell_ != nullptr; }

  // gfx_v9_0_hw_fini's part before a suspend: the CP's graphics and compute engines halted, then
  // the RLC stopped. Run with nothing outstanding; configure, startRlc and startRing start it all
  // again.
  void stop();

  // gfx_v9_0_soft_reset's GRBM_SOFT_RESET, held for 50 us: the CP, its fetcher and graphics and
  // compute halves, the RLC and the graphics pipeline reset in hardware, whatever their firmware
  // was doing. Every part, rather than those GRBM_STATUS says are busy, since it runs after stop().
  // The PSP's firmware is loaded and startRlc and startRing run again after it.
  void softReset();

  // Moves the ring from writing CP_RB0_WPTR to ringing `doorbell`, the dword at `index` in the
  // doorbell BAR, as gfx_v9_0_cp_gfx_resume sets it up when amdgpu uses one: the write pointer goes
  // to the memory the CP polls, and the doorbell wakes a CP the RLC has power-gated, which a
  // register write does not. Required before the RLC can gate the CP. Run while the ring is idle.
  void useDoorbell(volatile uint8_t *doorbell, uint32_t index);

  // The CP's context busy and empty signals, by which the RLC sees the engine idle, then
  // gfx_v9_0_update_gfx_clock_gating as amdgpu runs it in late init on this laptop: medium-grain
  // and coarse-grain clock gating and light sleep, in RLC safe mode. Run after useDoorbell, once
  // the engine has done its checks. False if the RLC is not running or did not enter safe mode.
  bool enableClockGating();

  // gfx_v9_0_update_gfx_clock_gating turning gating off, as amdgpu's suspend does before the RLC
  // and CP stop, in RLC safe mode, so the RLC and CP start again as they did at bind: the
  // registers enableClockGating changed written back as its first call found them, coarse-grain
  // and 3D gating before medium-grain gating and the CP's memory light sleep, as amdgpu orders
  // them. amdgpu's own disable leaves the coarse-grain overrides cleared and 3D gating's other
  // fields changed, and a reset that restarted the engines over them left the CP stalled before
  // its ring test. False if the RLC is not running or did not enter safe mode.
  bool disableClockGating();

  // gfx_v9_0_enable_gfx_cg_power_gating: RLC_PG_CNTL's GFX_POWER_GATING_ENABLE set in RLC safe
  // mode. False if the RLC is not running or did not enter safe mode.
  bool enablePowerGating();

  // gfx_v9_0_update_gfx_cg_power_gating turning it off, as amdgpu's suspend does before the RLC
  // stops: GFX_POWER_GATING_ENABLE and GFX_PIPELINE_PG_ENABLE cleared in RLC safe mode, and a
  // pipeline register read, which wakes the pipeline. Neither a reset nor stopping the RLC clears
  // them, so without this the RLC starts again with power gating on. Cleared whether or not the
  // RLC enters safe mode. False if it did not.
  bool disablePowerGating();

  // gfx_v9_0_ring_test_ring: a SET_UCONFIG_REG packet writing SCRATCH_REG0. True if the value lands
  // in time.
  bool testRing();

  // gfx_v9_0_ring_soft_recovery: every wave running in `vmid`, on any queue, killed through the
  // shader sequencer, in RLC safe mode while the RLC runs. The work they belong to then finishes,
  // without its results, so a ring stuck behind a shader that never ends goes on.
  void killWaves(uint32_t vmid);

  // Lets the CP raise end-of-pipe interrupts, and its privileged-register, privileged-instruction
  // and bad-opcode interrupts, so a packet the CP rejects shows up in the IH.
  void enableInterrupts();

  // gfx_v9_0_ring_emit_fence: a RELEASE_MEM that flushes caches, writes a fence and then raises an
  // end-of-pipe interrupt. Returns the fence's value.
  uint32_t signal();
  bool signalled(uint32_t value) const;

  // gfx_v9_0_ring_emit_ib_gfx with what amdgpu_ib_schedule puts around it for a job with no CE
  // packets.
  uint32_t submit(const Submission &submission) override;
  uint32_t completed() const override;

  uint64_t writePointer() const override { return wptr_; }
  uint64_t capacity() const override { return memory_.ring.size / 4; }
  uint64_t submissionDwords(size_t buffers) const override { return pm4SubmissionDwords(buffers); }

  uint64_t readPointer() const;
  uint64_t writtenBackReadPointer() const;

  // The dword at `index` in the ring, which wraps, for reporting what a stopped ring holds.
  uint32_t ringDword(uint64_t index) const;

private:
  void emit(uint32_t dword);
  // Pads with NOPs to amdgpu's 256-dword alignment and moves the write pointer.
  void commit();
  void select(uint32_t index) const;

  const Mmio &mmio_;
  Memory memory_;
  volatile uint8_t *doorbell_ = nullptr;
  // In dwords, from the ring's start; it only grows, and wraps when used as an index.
  uint64_t wptr_ = 0;
  uint32_t fenceValue_ = 0;

  // What enableClockGating's first call found in the registers it changes.
  struct Ungated {
    uint32_t mgcgOverride;
    uint32_t memorySleep;
    uint32_t cgcg3d;
    uint32_t wptrPoll;
    uint32_t cgcg;
  };
  std::optional<Ungated> ungated_;
};
} // namespace desktop::amdgpu
