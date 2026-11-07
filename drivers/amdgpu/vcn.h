/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU video engine
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"
#include "ring.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace desktop::amdgpu {

// VCN 1.0, the video engine of the Raven family, as vcn_v1_0.c drives it on Picasso: in static
// power gating mode (Picasso's pg_flags have VCN power gating but not its dynamic mode), with
// medium-grain clock gating, and with its firmware loaded by the PSP. A processor inside it, the
// VCPU, runs that firmware and the rings: one decode ring, driven by the ring buffer controller
// (RBC) with packets that write the VCPU's command registers, and two encode rings of the
// firmware's own commands. A third ring, the JPEG decoder's, is pointed at a page and never used.
//
// The engine reaches memory through the MMHUB, in VMID 0 for its firmware, stack, context and
// rings, which are in the carve-out and so reach memory through the hub's system aperture. Each
// ring's indirect buffers run in the VMID their submission names. Every ring writes its fences to
// `fences` and raises an interrupt after each (IH client VCN; kSourceDecode or kSourceEncode).
//
// The SMU powers the engine up and down (smu10::kPowerUpVcn, kPowerDownVcn); start() follows the
// first and stop() precedes the second. Neither touches the SMU.
class Vcn {
public:
  struct Memory {
    // Where the PSP loaded the firmware in its trusted region, and the size amdgpu gives the
    // VCPU's cache window over it: the whole file's, plus four bytes, page-aligned.
    uint64_t firmware = 0;
    uint32_t firmwareSize = 0;
    CarveOutRange stack;
    CarveOutRange context;
    // Each ring a power-of-two number of dwords.
    CarveOutRange decodeRing;
    CarveOutRange encodeRings[2];
    CarveOutRange jpegRing;
    // One page for every ring's fences.
    CarveOutRange fences;
  };

  // amdgpu_vcn.h's sizes for the VCPU's stack and context.
  static constexpr size_t kStackSize = 128 << 10;
  static constexpr size_t kContextSize = 512 << 10;
  static constexpr size_t kRingSize = 4096;
  static constexpr unsigned kEncodeRings = 2;

  // The IH sources (irqsrcs_vcn_1_0.h) the rings' traps arrive as, under IH client 0x10: the
  // decode ring's system message, and each encode ring's, the second one on.
  static constexpr uint8_t kClient = 0x10;
  static constexpr uint8_t kSourceDecode = 124;
  static constexpr uint8_t kSourceEncode = 119;

  // `gbAddrConfig` is GB_ADDR_CONFIG after the graphics golden settings, which the engine is told
  // as its tiling configuration.
  Vcn(const Mmio &mmio, const Memory &memory, uint32_t gbAddrConfig);

  // vcn_v1_0_start_spg_mode: the tiles powered up, clock gating overridden, the memory interface
  // and the VCPU's three cache windows set up, the VCPU taken out of reset and waited on to report
  // idle, resetting it again up to ten times, then each ring started from its first dword. False
  // if the VCPU never reported idle.
  bool start();

  // vcn_v1_0_stop_spg_mode, once the rings are idle: the memory interface drained and stalled, the
  // VCPU put in reset, clock gating handed back and the tiles powered down. False, after doing all
  // of it, if one of its waits timed out.
  bool stop();

  bool running() const { return running_; }

  // Where the PSP put the firmware, which a reload after waking may change.
  void setFirmware(uint64_t address) { memory_.firmware = address; }

  // A ring of the engine, which runs submissions as a kernel ring does. Its write pointer counts
  // every dword written since the engine was made, across stops and starts; each start puts the
  // hardware's pointers back at the ring's first dword, so nothing written before it runs again.
  class Ring : public CommandRing {
  public:
    uint32_t completed() const override;
    uint64_t writePointer() const override { return wptr_; }
    uint64_t capacity() const override { return ring_.size / 4; }

    // The last fence value handed out.
    uint32_t issued() const { return fenceValue_; }

    // The dword at `position`, in dwords from the ring's first, for a report after a stall.
    uint32_t at(uint64_t position) const;

  protected:
    Ring(const Mmio &mmio, CarveOutRange ring, CarveOutRange fence)
        : mmio_(mmio), ring_(ring), fence_(fence) {}

    void emit(uint32_t dword);
    // Pads with `nop` to a multiple of `alignment` dwords and publishes. The caller then moves
    // the hardware's write pointer to position().
    void pad(uint64_t alignment, uint32_t nop, unsigned dwordsPerNop);
    // Where the next dword goes, in dwords from the ring's start, as the hardware counts.
    uint32_t position() const {
      return static_cast<uint32_t>((wptr_ - origin_) % (ring_.size / 4));
    }
    // The ring starts again from its first dword.
    void restart() { origin_ = wptr_; }

    const Mmio &mmio_;
    CarveOutRange ring_;
    // A dword in the engine's fence page.
    CarveOutRange fence_;
    uint64_t wptr_ = 0;
    uint64_t origin_ = 0;
    uint32_t fenceValue_ = 0;

    friend class Vcn;
  };

  // The decode ring, whose packets write the VCPU's registers (vcn_v1_0_dec_ring_vm_funcs).
  class DecodeRing final : public Ring {
  public:
    uint32_t submit(const Submission &submission) override;
    uint64_t submissionDwords(size_t buffers) const override;
    uint64_t readPointer() const;

  private:
    DecodeRing(const Mmio &mmio, CarveOutRange ring, CarveOutRange fence)
        : Ring(mmio, ring, fence) {}

    // PACKET0: one register write.
    void writeRegister(const Register &reg, uint32_t value);
    // The VCPU writes or polls a register for the ring (VCN_DEC_CMD_WRITE_REG and
    // VCN_DEC_CMD_REG_READ_COND_WAIT), which the ring itself cannot reach.
    void vcpuWrite(uint32_t index, uint32_t value);
    void vcpuWait(uint32_t index, uint32_t value, uint32_t mask);
    void commit();

    friend class Vcn;
  };

  // An encode ring, of the firmware's own commands (vcn_v1_0_enc_ring_vm_funcs).
  class EncodeRing final : public Ring {
  public:
    uint32_t submit(const Submission &submission) override;
    uint64_t submissionDwords(size_t buffers) const override;
    uint64_t readPointer() const;

  private:
    EncodeRing(const Mmio &mmio, CarveOutRange ring, CarveOutRange fence, unsigned index)
        : Ring(mmio, ring, fence), index_(index) {}

    void commit();

    unsigned index_;

    friend class Vcn;
  };

  DecodeRing &decode() { return decode_; }
  EncodeRing &encode(unsigned index) { return encode_[index]; }

  // amdgpu_vcn_dec_ring_test_ring: the ring writes a value to a scratch register. True if it lands
  // within amdgpu's 100 ms.
  bool testDecodeRing();

  // amdgpu_vcn_enc_ring_test_ring: an END command, and the ring's read pointer must move within
  // 100 ms.
  bool testEncodeRing(unsigned index);

  // What amdgpu's indirect buffer tests give the engine. The decoder's messages
  // (amdgpu_vcn_dec_get_create_msg and _destroy_msg) create a session for a 1920x1088 stream and
  // destroy it; each fills the start of a page, the rest of which is zero. An indirect buffer
  // (amdgpu_vcn_dec_send_msg's) hands the decoder a message by its address in the submission's
  // VMID. The encoder's (amdgpu_vcn_enc_get_create_msg and _destroy_msg) initialize or close a
  // session whose memory is a buffer of kEncodeSessionSize. The encoder parses its indirect buffer
  // to the length the ring gives as a series of packets, each led by its size, so the length counts
  // the three packets alone, as amdgpu's does (its buffer is 16 dwords, its length 13): on the
  // laptop, one that went on with three zero dwords never finished.
  static constexpr size_t kEncodeSessionSize = (128 << 10) + 4096;
  static constexpr uint32_t kEncodeInitialize = 0x08000001;
  static constexpr uint32_t kEncodeClose = 0x08000002;
  static std::array<uint32_t, 14> decodeCreateMessage(uint32_t session);
  static std::array<uint32_t, 6> decodeDestroyMessage(uint32_t session);
  std::array<uint32_t, 16> decodeIndirect(uint64_t message) const;
  static std::array<uint32_t, 13> encodeIndirect(uint32_t session, uint64_t buffer,
                                                 uint32_t operation);

  // What the engine's registers say, for a report after a ring stalls.
  struct Report {
    const Register *reg;
    uint32_t value;
  };
  template <typename Each> void report(Each &&each) const {
    for (const auto *reg :
         {&kUvdPowerStatus, &kUvdPgfsmStatus,  &kUvdStatus,         &kUvdSoftReset,
          &kUvdVcpuCntl,    &kUvdLmiStatus,    &kUvdLmiCtrl2,       &kUvdMasterInterruptEnable,
          &kUvdContextId,   &kUvdGpcomVcpuCmd, &kUvdGpcomVcpuData0, &kUvdGpcomVcpuData1,
          &kUvdRbcRbCntl,   &kUvdRbcRbRptr,    &kUvdRbcRbWptr,      &kUvdRbcIbVmid,
          &kUvdRbcIbBarLow, &kUvdRbcIbSize,    &kUvdRbRptr,         &kUvdRbWptr,
          &kUvdRbRptr2,     &kUvdRbWptr2}) {
      each(Report{reg, mmio_.read(*reg)});
    }
  }

private:
  void disableClockGating();
  void enableClockGating();
  // Polls `reg` until its `mask` bits equal `value`, for amdgpu's 100 ms (SOC15_WAIT_ON_RREG).
  bool waitFor(const Register &reg, uint32_t value, uint32_t mask) const;

  const Mmio &mmio_;
  Memory memory_;
  uint32_t gbAddrConfig_;
  DecodeRing decode_;
  EncodeRing encode_[kEncodeRings];
  bool running_ = false;
};
} // namespace desktop::amdgpu
