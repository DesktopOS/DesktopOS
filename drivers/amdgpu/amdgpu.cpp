/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "compute.h"
#include "context.h"
#include "dcn.h"
#include "display.h"
#include "firmware.h"
#include "gfx.h"
#include "gfxoff.h"
#include "heap.h"
#include "hub.h"
#include "ih.h"
#include "info.h"
#include "modeset.h"
#include "native.h"
#include "panel.h"
#include "pipe.h"
#include "psp.h"
#include "registers.h"
#include "sdma.h"
#include "server.h"
#include "smu.h"
#include "socgating.h"
#include "submitter.h"
#include "vbios.h"
#include "vcn.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <gpu.capnp.h>
#include <gpu.rpc.h>
#include <limits>
#include <memory>
#include <optional>
#include <pci/pci.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <span>
#include <string>
#include <tuple>
#include <unistd.h>
#include <vector>

// The integrated GPU of Raven-family APUs. So far this identifies the chip, reports the state
// firmware left it in, has the PSP load the engines' firmware, and brings up SDMA, the IH, the CP's
// graphics ring and one compute queue, checking each; see README.md for the bring-up plan.
namespace desktop::amdgpu {
namespace {
constexpr size_t kPageSize = 0x1000;

constexpr size_t kVendorId = 0x00;
constexpr size_t kDeviceId = 0x02;
constexpr size_t kRevisionId = 0x08;
constexpr uint16_t kAmd = 0x1002;

// The BAR holding the registers on every soc15 chip. BAR 0 is the frame buffer aperture and BAR 2
// the doorbells.
constexpr unsigned kRegisterBar = 5;

// A strap revision at or above this is a Raven2 part, as in amdgpu's soc15_common_early_init.
constexpr uint32_t kRaven2Revision = 8;

struct Chip {
  uint16_t device;
  const char *name;
  // The prefix linux-firmware gives this chip's files.
  const char *firmware;
  const IpBases *bases;
  // Whether amdgpu resets it after a hang (soc15_asic_reset): Picasso, but not the original Raven,
  // which "doesn't have full asic reset", nor Raven2.
  bool resets;
};

// Device IDs amdgpu gives CHIP_RAVEN, whose variants it tells apart by device ID and strap
// revision.
constexpr Chip kChips[] = {
    {0x15dd, "Raven", "raven", &kVega10Bases, false},
    {0x15d8, "Picasso", "picasso", &kVega10Bases, true},
};
constexpr Chip kRaven2 = {0x15dd, "Raven2", "raven2", &kVega10Bases, false};

// The firmware the PSP loads, in the order amdgpu loads it, by linux-firmware's file names. The RLC
// is named separately, since its file depends on the package; see rlcFirmware.
constexpr const char *kFirmwareNames[] = {"asd", "sdma", "ce", "pfp", "me", "mec", "mec2"};

// A Picasso in an AM4 socket takes a different RLC image, which amdgpu's
// gfx_v9_0_init_rlc_microcode recognizes by PCI revision.
bool isAm4Picasso(uint8_t revision) {
  return ((revision >= 0xc8) && (revision <= 0xcf)) || ((revision >= 0xd8) && (revision <= 0xdf));
}

// Where a carve-out's CPU access is checked: far from the firmware framebuffer at its start and the
// region amdgpu gives the PSP at its end.
constexpr uint64_t kCarveOutProbe = 1ull << 30;
constexpr size_t kProbeBytes = 64;

// Where the driver's own structures go in the carve-out. The firmware framebuffer is at its start,
// sized by the screen mode, so they go at the end: the PSP's trusted region in the top 4 MB, where
// amdgpu places it and aligned to its size as the PSP prefers, and everything else in the 4 MB
// below: the PSP's ring, fence and command buffer; the MMHUB's context 0 page table and default
// page; SDMA's ring and writeback page; the IH's write pointer writeback and ring; the RLC's
// clear-state buffer and jump tables; the CP's graphics ring and writeback page; the compute
// queue's ring, writeback page, MQD and end-of-pipe buffer; the page the SMU copies its clock
// table to; the buffer SDMA fills; the firmware staging area; and, in the last megabyte, the video
// engine's stack, context, rings and fences and what its check runs.
constexpr uint64_t kTmrSize = 4ull << 20;
constexpr uint64_t kWorkSize = 4ull << 20;
constexpr uint64_t kRingOffset = 0;
constexpr uint64_t kFenceOffset = 0x1000;
constexpr uint64_t kCommandOffset = 0x2000;
constexpr uint64_t kPageTableOffset = 0x3000;
constexpr uint64_t kDefaultPageOffset = 0x4000;
constexpr uint64_t kSdmaRingOffset = 0x5000;
constexpr uint64_t kSdmaWritebackOffset = 0x6000;
constexpr uint64_t kIhWritebackOffset = 0x7000;
constexpr uint64_t kIhRingOffset = 0x40000;
constexpr size_t kIhRingSize = 0x10000;
constexpr uint64_t kClearStateOffset = 0x8000;
constexpr uint64_t kGfxWritebackOffset = 0x9000;
constexpr uint64_t kGfxRingOffset = 0x50000;
constexpr size_t kGfxRingSize = 0x4000;
constexpr uint64_t kJumpTableOffset = 0x60000;
constexpr uint64_t kMqdOffset = 0xa000;
constexpr uint64_t kEopOffset = 0xb000;
constexpr uint64_t kComputeWritebackOffset = 0xc000;
constexpr uint64_t kSmuTableOffset = 0xd000;
constexpr uint64_t kComputeRingOffset = 0x74000;
constexpr size_t kComputeRingSize = 0x4000;

// The BAR holding the doorbells, and the compute queue's: the first MEC's first pipe and queue, as
// amdgpu's first compute ring, with the doorbell amdgpu gives that ring on Vega
// (AMDGPU_DOORBELL64_MEC_RING0, a 64-bit doorbell, so twice that in dwords).
constexpr unsigned kDoorbellBar = 2;
constexpr uint32_t kComputeMe = 1;
constexpr uint32_t kComputePipe = 0;
constexpr uint32_t kComputeQueue = 0;
constexpr uint32_t kComputeDoorbellIndex = 3 * 2;

// The graphics ring's doorbell, in dwords: AMDGPU_DOORBELL64_GFX_RING0 (0x8b) doubled, as amdgpu
// sets it on Vega 10 and Raven (trace: CP_RB_DOORBELL_CONTROL 0x40000458).
constexpr uint32_t kGraphicsDoorbellIndex = 0x8b * 2;

// The translation check: a second queue on the same pipe, in VMID 1, with the next doorbell
// (AMDGPU_DOORBELL64_MEC_RING1), its page tables from a pool of their own, and its memory mapped at
// an ordinary address in VMID 1, with an unmapped page in the same page table to fault on.
constexpr uint32_t kTranslatedQueue = 1;
constexpr uint32_t kTranslatedDoorbellIndex = 4 * 2;
constexpr uint64_t kTranslatedMqdOffset = 0x94000;
constexpr uint64_t kProcessBase = 0x100000000;
constexpr uint64_t kProcessRingOffset = 0;
constexpr uint64_t kProcessWritebackOffset = 0x10000;
constexpr uint64_t kProcessEopOffset = 0x11000;
constexpr uint64_t kProcessSystemOffset = 0x20000;
constexpr uint64_t kProcessIndirectOffset = 0x30000;
constexpr uint64_t kProcessTargetOffset = 0x40000;
constexpr uint64_t kUnmappedOffset = 0x100000;

// The two ways the translation check maps a page of system memory for the queue to write a fence
// to, one page each: MTYPE NC and snooped, as amdgpu maps clients' cached GTT memory, and MTYPE UC
// and snooped, as its GART maps its own GTT memory and so its fences.
struct SystemPage {
  const char *name;
  uint64_t flags;
  // Whether a RELEASE_MEM's value is in memory when its interrupt arrives. A value written to NC
  // memory stays in the GPU's L2 until the next release writes the L2 back.
  bool immediate;
};
constexpr SystemPage kSystemPages[] = {
    {"NC", PageTables::kSystemReadWrite, false},
    {"UC", PageTables::kSystemUncachedReadWrite, true},
};

// The firmware gfx_v9_0_check_fw_write_wait requires on Raven and Picasso before it has the rings
// write and wait in one WAIT_REG_MEM, which their VM flushes need (see pm4::vmFlush): at least
// these versions, each with a feature version of at least kWriteWaitFeature.
struct FirmwareMinimum {
  const char *name;
  uint32_t version;
};
constexpr FirmwareMinimum kWriteWaitFirmware[] = {{"me", 0x9c}, {"pfp", 0xb1}, {"mec", 0x192}};
constexpr uint32_t kWriteWaitFeature = 42;

// The invalidation engines amdgpu's allocation gives the graphics ring and the first compute ring
// on the GFXHUB.
constexpr uint32_t kGfxInvalidationEngine = 0;
constexpr uint32_t kComputeInvalidationEngine = 1;

// The video engine's rings, decode then the two encode rings, as the submitters and timelines
// number them, and the invalidation engines amdgpu gives them on the MMHUB, where SDMA's ring has
// engine 0 (on the laptop: "ring vcn_dec uses VM inv eng 1 on hub 8", then 4 and 5).
constexpr unsigned kVideoRings = 1 + Vcn::kEncodeRings;
constexpr uint32_t kVideoInvalidationEngines[kVideoRings] = {1, 4, 5};
constexpr const char *kVideoRingNames[kVideoRings] = {
    "video decode ring", "first video encode ring", "second video encode ring"};
static_assert(kVideoDecodeTimeline + kVideoRings == kPresentTimeline);

// How long the video engine's rings must be idle before it is powered down (VCN_IDLE_TIMEOUT).
constexpr auto kVideoIdle = std::chrono::seconds(1);

// Where the check's context maps what the video engine reads in VMID 1: an indirect buffer page,
// the decoder's two messages and the encoder's session buffer.
constexpr uint64_t kProcessVideoIndirectOffset = 0x50000;
constexpr uint64_t kProcessVideoMessageOffset = 0x52000;
constexpr uint64_t kProcessVideoSessionOffset = 0x60000;

// The submission check's rounds: which kernel ring runs each, which of its two pages the context's
// target address is mapped to when it does, and whether the ring should flush the VMID first. Each
// ring flushes on its first round and after the page changes, where a stale translation would put
// the value in the other page. In the fifth round nothing has changed since the compute queue's
// last flush, so it skips one; in the sixth the graphics ring flushes, since it has not flushed
// since the page changed.
struct SubmissionRound {
  bool graphics;
  unsigned page;
  bool flush;
};
constexpr SubmissionRound kSubmissionRounds[] = {
    {true, 0, true},  {false, 0, true},  {true, 1, true},
    {false, 0, true}, {false, 0, false}, {true, 0, true},
};
// Where each round's indirect buffer starts in its page.
constexpr uint64_t kIndirectStride = 256;
// The timelines the check reports each ring's rounds on.
constexpr uint32_t kGfxTimeline = 1;
constexpr uint32_t kComputeTimeline = 2;

// The boot option that has the driver end its checks with a write to an unmapped page, which stops
// the first MEC, instead of serving clients.
constexpr const char *kFaultCheckOption = "amdgpufault";

// The boot option that keeps the graphics engine powered while idle: gfxoff=0. See gfxoff.h.
constexpr const char *kGfxOffOption = "gfxoff";
// gfxcg=0 leaves graphics clock gating off while still letting the engine power off.
constexpr const char *kGfxCgOption = "gfxcg";
// soccg=0 leaves the clock gating outside the graphics and video engines as firmware set it. See
// socgating.h.
constexpr const char *kSocCgOption = "soccg";

// The boot option that has the driver, once bring-up has settled, suspend the device and resume it
// as if the machine had slept, without the power going: amdgpucycle=1. The panel goes dark and
// comes back, which checks its power-down and power-up sequences on their own.
constexpr const char *kCycleOption = "amdgpucycle";

// paneloff=0 on the boot line leaves the panel powered while the screen is blank, as before the
// driver switched it off (switchPanel).
constexpr const char *kPanelOffOption = "paneloff";
constexpr auto kCycleSettle = std::chrono::seconds(2);
constexpr auto kCycleDark = std::chrono::seconds(1);

// How long a suspend waits for the kernel rings to finish what clients gave them.
constexpr auto kDrainTimeout = std::chrono::seconds(2);

// How long a ring may hold clients' work without finishing any before the GPU is reset: amdgpu's
// default timeout for every ring (amdgpu_device_get_job_timeout_settings).
constexpr auto kHangTimeout = std::chrono::seconds(2);
// How long a hung graphics ring or compute queue has its oldest submission's waves killed, again
// and again, before the GPU is reset instead (amdgpu_ring_soft_recovery's deadline).
constexpr auto kWaveKillTime = std::chrono::milliseconds(10);
// How many resets within kResetWindow one program's work may need before the driver stops serving
// it, so a client that hangs the GPU again at once cannot keep the screen going dark; and how many
// the device makes, whoever needed them, before it stops serving every client.
constexpr size_t kResetLimit = 3;
constexpr size_t kDeviceResetLimit = 8;
constexpr auto kResetWindow = std::chrono::seconds(60);
// How long a reset waits for the SMU to answer DeviceDriverReset.
constexpr auto kResetAnswerTimeout = std::chrono::seconds(1);

// What the driver's own context may allocate: anything there is. Its system memory is the driver's.
constexpr Context::Limits kDriverLimits{.vramReserve = 0,
                                        .gtt = std::numeric_limits<uint64_t>::max()};

// The frame buffer memory kept for the display's clients, which present only from frame buffer
// memory (GpuResource.present refuses system memory), so no other context may take it. Two outputs
// at 3840x2160, four bytes a pixel and three surfaces each (Mesa's display WSI keeps three), need
// about 200 MB, and twice that while a context a reset lost still has buffers on the screen
// (NativeServer::kVmidsKeptForDisplay); the rest is room for what the compositor draws in between.
// At most a quarter of the heap, so a small carve-out still leaves most of it to everyone.
constexpr uint64_t kDisplayReserve = 512ull << 20;

// The system memory a context may hold when the machine's size is unknown.
constexpr uint64_t kFallbackGtt = 1ull << 30;

// What a client's context may allocate: the frame buffer memory left once the display's share is
// kept, and half the machine's memory, which is what amdgpu's GTT comes to by default (TTM's limit
// on the pages GPU drivers allocate). Linux holds every client together to that; here each context
// may have it, charged to its client, whose page limit and the out-of-memory killer weigh it.
Context::Limits clientLimits(const CarveOutHeap &heap) {
  Context::Limits limits{.vramReserve = std::min(kDisplayReserve, heap.size() / 4),
                         .gtt = kFallbackGtt};
  SystemMemoryInfo memory{};
  if (base::systemMemoryInfo(&memory) == SystemCallError::kSuccess) {
    limits.gtt = memory.totalPages * memory.pageSize / 2;
  } else {
    base::logWarning("The machine's memory is unknown: each GPU context may hold %llu MB of it.",
                     static_cast<unsigned long long>(limits.gtt >> 20));
  }
  return limits;
}

// The frame buffer memory amdgpu keeps for firmware on this chip, whatever the scanout needs
// (AMDGPU_VBIOS_VGA_ALLOCATION, kept on Raven by amdgpu_gmc_get_vbios_allocations).
constexpr uint64_t kVgaAllocation = 9ull << 20;

// The panel's rows, where the driver lights it, start on 64 pixels, as a connector's do (pipe.cpp).
constexpr size_t kPanelPitchAlignment = 64;

// The kernel interface queue, where amdgpu puts it on this chip (the second MEC's second pipe) with
// the doorbell amdgpu gives it (AMDGPU_DOORBELL64_KIQ), and its memory.
constexpr uint32_t kKiqMe = 2;
constexpr uint32_t kKiqPipe = 1;
constexpr uint32_t kKiqQueue = 0;
constexpr uint32_t kKiqDoorbellIndex = 0;
constexpr uint64_t kKiqRingOffset = 0xa0000;
constexpr uint64_t kKiqMqdOffset = 0xa4000;
constexpr uint64_t kKiqWritebackOffset = 0xa5000;
constexpr uint64_t kKiqEopOffset = 0xa6000;
constexpr size_t kPspPage = 0x1000;

// The buffer SDMA's first fill writes, with a guard dword on each side that it must leave alone.
constexpr uint64_t kFillOffset = 0x10000;
constexpr size_t kFillSize = 0x10000;
constexpr uint32_t kFillPattern = 0xa5c3e1f0;
constexpr uint32_t kFillGuard = 0x5a5a5a5a;

// The IH entries the checks wait for (soc15_ih_clientid.h, irqsrcs_sdma0_4_0.h, irqsrcs_gfx_9_0.h):
// SDMA's trap, and the CP's end-of-pipe interrupt.
constexpr uint8_t kClientSdma0 = 0x08;
constexpr uint8_t kSourceSdmaTrap = 224;
constexpr uint8_t kClientGrbmCp = 0x14;
constexpr uint8_t kSourceCpEndOfPipe = 181;
// The CP rejecting a packet: a bad opcode, or a privileged register or instruction.
constexpr uint8_t kSourceCpBadOpcode = 183;
constexpr uint8_t kSourceCpPrivReg = 184;
constexpr uint8_t kSourceCpPrivInstr = 185;
// A GPUVM fault: from the GFXHUB's UTCL2 or the MMHUB's VMC, source 0 for either
// (irqsrcs_vmc_1_0.h, irqsrcs_utcl2_1_0.h).
constexpr uint8_t kClientVmc = 0x12;
constexpr uint8_t kClientUtcl2 = 0x1b;
constexpr uint8_t kSourceVmFault = 0;
// The first pipe's flip completing (irqsrcs_dcn_1_0.h): client DCE, source HUBP0_FLIP_INTERRUPT.
constexpr uint8_t kClientDce = 0x04;
// The first pipe's flip interrupt; each later pipe's is the next source.
constexpr uint8_t kSourceHubp0Flip = 0x4f;
// How long the flip check waits for the flip to complete: several frames at 60 Hz.
constexpr auto kFlipTimeout = std::chrono::milliseconds(100);

// The interrupt checks: how many fences with interrupts an engine writes one after another, each
// waited for before the next so that every one needs the vector re-armed, and how long each may
// take. The wait polls the count the pump keeps, so its granularity is the poll's; the reported
// latency is the pump's timestamp and does not depend on it.
constexpr unsigned kInterruptRounds = 3;
constexpr auto kInterruptTimeout = std::chrono::seconds(1);
constexpr uint64_t kInterruptPollMicroseconds = 1000;

// How long a client's submission may stay pending before its ring's state is logged, and how often
// that is checked. Work on this GPU takes microseconds to milliseconds, so a second means a ring
// that stopped or an interrupt that never came.
constexpr auto kOverdueSubmission = std::chrono::seconds(1);
constexpr uint64_t kOverdueCheckMicroseconds = 250000;

// How many IH entries the pump logs whole, in case something unexpected floods the ring.
constexpr unsigned kLoggedEntries = 16;

// Where firmware is copied for the PSP to read, in the same 4 MB, and how much room it has. The
// images this driver loads take about 700 KB.
constexpr uint64_t kStagingOffset = 1ull << 20;
constexpr uint64_t kStagingSize = 2ull << 20;

// The video engine's memory, after the staging area, which firmware is loaded through again on
// waking: the VCPU's stack and context, as amdgpu lays them out, its rings, its fences, and the
// messages, indirect buffers and session buffer its check uses.
constexpr uint64_t kVcnStackOffset = 3ull << 20;
constexpr uint64_t kVcnContextOffset = kVcnStackOffset + Vcn::kStackSize;
constexpr uint64_t kVcnDecodeRingOffset = kVcnContextOffset + Vcn::kContextSize;
constexpr uint64_t kVcnEncodeRingOffset = kVcnDecodeRingOffset + Vcn::kRingSize;
constexpr uint64_t kVcnJpegRingOffset = kVcnEncodeRingOffset + 2 * Vcn::kRingSize;
constexpr uint64_t kVcnFenceOffset = kVcnJpegRingOffset + Vcn::kRingSize;
constexpr uint64_t kVcnMessageOffset = kVcnFenceOffset + 0x1000;
constexpr uint64_t kVcnIndirectOffset = kVcnMessageOffset + 0x2000;
constexpr uint64_t kVcnSessionOffset = kVcnIndirectOffset + 0x1000;
static_assert(kVcnSessionOffset + Vcn::kEncodeSessionSize <= kWorkSize);
static_assert(kStagingOffset + kStagingSize <= kVcnStackOffset);

// psp_gfx_if.h's psp_gfx_fw_type values for the images this driver loads.
constexpr uint32_t kFwTypeCpMe = 1;
constexpr uint32_t kFwTypeCpPfp = 2;
constexpr uint32_t kFwTypeCpCe = 3;
constexpr uint32_t kFwTypeCpMec = 4;
constexpr uint32_t kFwTypeCpMecJumpTable1 = 5;
constexpr uint32_t kFwTypeCpMecJumpTable2 = 6;
constexpr uint32_t kFwTypeRlcG = 8;
constexpr uint32_t kFwTypeSdma0 = 9;
constexpr uint32_t kFwTypeRlcRestoreListGpm = 20;
constexpr uint32_t kFwTypeRlcRestoreListSrm = 21;
constexpr uint32_t kFwTypeRlcRestoreListCntl = 22;
constexpr uint32_t kFwTypeVcn = 13;

// Header offsets past amdgpu_ucode.h's common header, in bytes from the file's start: each header's
// feature version (gfx_firmware_header_v1_0, sdma_firmware_header_v1_0, rlc_firmware_header_v2_0,
// and psp_firmware_header_v1_0, whose field there amdgpu reports as ASD's),
// gfx_firmware_header_v1_0's jump table, whose offset and size are in dwords from the image, and
// rlc_firmware_header_v2_1's three save/restore lists.
constexpr size_t kCpFeatureVersion = 32;
constexpr size_t kSdmaFeatureVersion = 32;
constexpr size_t kPspFeatureVersion = 32;
constexpr size_t kCpJumpTableOffset = 36;
constexpr size_t kCpJumpTableSize = 40;
constexpr size_t kRlcFeatureVersion = 32;
constexpr size_t kRlcListCntlVersion = 108;
constexpr size_t kRlcListCntlFeature = 112;
constexpr size_t kRlcListCntlSize = 116;
constexpr size_t kRlcListCntlOffset = 120;
constexpr size_t kRlcListGpmVersion = 124;
constexpr size_t kRlcListGpmFeature = 128;
constexpr size_t kRlcListGpmSize = 132;
constexpr size_t kRlcListGpmOffset = 136;
constexpr size_t kRlcListSrmVersion = 140;
constexpr size_t kRlcListSrmFeature = 144;
constexpr size_t kRlcListSrmSize = 148;
constexpr size_t kRlcListSrmOffset = 152;

// One image the PSP loads: a whole file's image or part of one.
struct Image {
  std::string name;
  uint32_t type;
  std::span<const uint8_t> bytes;
};

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

// Writes dwords to memory the GPU reads; the caller publishes them.
void writeDwords(volatile uint8_t *at, std::span<const uint32_t> dwords) {
  for (size_t i = 0; i < dwords.size(); ++i) {
    write32(at + 4 * i, dwords[i]);
  }
}

// Whether callers get a GPU. Callers that arrive while the driver is still bringing the GPU up wait
// for it; if that fails, every call answers kNoCall, so a client looking for a GPU moves on to the
// next. See drivers/gpu.md.
class Gate {
public:
  explicit Gate(base::Executor &executor) : waiting_(executor) {}

  // Serves callers through `server`, or, if null, turns them away.
  void open(NativeServer *server) {
    server_ = server;
    decided_ = true;
    waiting_.notify();
  }

  // Returns once bring-up has decided whether callers are served. Always true.
  base::Async<bool> untilDecided() {
    while (!decided_) {
      co_await waiting_;
    }
    co_return true;
  }

  // The server once bring-up has decided, or null if callers are turned away.
  base::Async<NativeServer *> server() {
    while (!decided_) {
      co_await waiting_;
    }
    co_return server_;
  }

private:
  NativeServer *server_ = nullptr;
  bool decided_ = false;
  base::Waiters waiting_;
};

// The GPU class interface behind the gate, as one kind of caller reaches it: through the display's
// accelerator, whose resources may be presented, or through the gpu device, whose may not.
class GpuFront : public rpc::Gpu::Service {
public:
  GpuFront(Gate &gate, bool presents, Client client)
      : gate_(gate), presents_(presents), client_(std::move(client)) {}

  base::rpc::Handled capabilities(CapabilitiesContext context) override {
    auto *server = co_await gate_.server();
    if (!server) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    server->capabilities(std::move(context), client_.display);
  }

  base::rpc::Handled createContext(CreateContextContext context) override {
    auto *server = co_await gate_.server();
    if (!server) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    server->createContext(std::move(context), presents_, client_);
  }

  base::rpc::Handled adopt(AdoptContext context) override {
    auto *server = co_await gate_.server();
    if (!server) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    server->adopt(std::move(context), presents_);
  }

  base::rpc::Handled powerReport(PowerReportContext context) override {
    auto *server = co_await gate_.server();
    if (!server) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    server->powerReport(std::move(context));
  }

  base::rpc::Handled powerSample(PowerSampleContext context) override {
    auto *server = co_await gate_.server();
    if (!server) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    server->powerSample(std::move(context));
  }

private:
  Gate &gate_;
  const bool presents_;
  const Client client_;
};

// Appends a line, formatted as by printf, to a report.
[[gnu::format(printf, 2, 3)]] void appendLine(std::string &report, const char *format, ...) {
  char text[240];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(text, sizeof(text), format, arguments);
  va_end(arguments);
  report += text;
  report += '\n';
}

// What suspending and resuming the device does, which the driver supplies.
class Suspendable {
public:
  virtual base::Async<bool> suspendDevice() = 0;
  virtual base::Async<bool> resumeDevice() = 0;

protected:
  ~Suspendable() = default;
};

// Every bound device is reachable by its manager-assigned names, so the driver accepts callers and
// answers them as a display, whose accelerator is the GPU behind the gate, or, for the gpu device
// it presents, as that GPU. Each gpu connection names its caller, as the Device Manager does, so
// the server can limit and blame each client; the display's accelerator serves only programs that
// may open the display. Each connection's contexts are charged to the program that opened it,
// which the Device Manager passes with the connection.
class Callers : public rpc::DeviceProvider::Service, public Accelerators {
public:
  Callers(base::Executor &executor, Suspendable &device)
      : executor_(executor), device_(device), gate_(executor) {}

  // Refused (kNotFound) when the device cannot be brought back; see Suspend and resume in the
  // README.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!co_await device_.suspendDevice()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (!co_await device_.resumeDevice()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (std::string_view(context.params().getClass().cStr()) == "gpu") {
      // A GPU call can wait for bring-up, so a server goes once idle too.
      std::erase_if(gpuServers_, [](const GpuCaller &caller) {
        return caller.server->finished() && caller.server->idle();
      });
      Client client{.session = context.params().getSession(),
                    .application = context.params().getApplication().cStr(),
                    .payer = payerOf(context)};
      for (auto scope : context.params().getScopes()) {
        client.display = client.display || (std::string_view(scope.cStr()) == "display");
      }
      GpuCaller caller;
      caller.front = std::make_unique<GpuFront>(gate_, false, std::move(client));
      caller.server = std::make_unique<rpc::Gpu::Server>(
          executor_, context.paramHandles.client.take(), *caller.front);
      caller.server->start();
      gpuServers_.push_back(std::move(caller));
      context.reply();
      co_return;
    }
    if (!display_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    // Callers that have gone, swept here since a connection is the next thing to happen. A server
    // goes once idle too, and the Display.outputs calls a caller left waiting are dropped first,
    // or it never would be.
    std::erase_if(servers_, [this](const DisplayCaller &caller) {
      if (!caller.server->finished()) {
        return false;
      }
      display_->forget(caller.server->transport());
      return caller.server->idle();
    });
    DisplayCaller caller;
    caller.payer = payerOf(context);
    caller.server = std::make_unique<rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), *display_);
    caller.server->start();
    servers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // The accelerator asked for on a display connection presents, and charges its contexts to the
  // connection's payer. The service outlives the connection if its caller keeps the accelerator.
  std::unique_ptr<rpc::Gpu::Service> accelerate(const base::rpc::Server &caller) override {
    auto found = std::find_if(servers_.begin(), servers_.end(), [&caller](const auto &server) {
      return &server.server->transport() == &caller;
    });
    return std::make_unique<GpuFront>(
        gate_, true,
        Client{.display = true, .payer = (found == servers_.end()) ? nullptr : found->payer});
  }

  void show(AmdDisplay &display) { display_ = &display; }

  Gate &gate() { return gate_; }

private:
  // The process a connection's memory is charged to, null if it carries none.
  static Payer payerOf(ConnectContext &context) {
    base::Process payer(context.paramHandles.payer.take());
    return payer.valid() ? std::make_shared<const base::Process>(std::move(payer)) : nullptr;
  }

  // A display connection's server and the process that opened it.
  struct DisplayCaller {
    std::unique_ptr<rpc::Display::Server> server;
    Payer payer;
  };

  // A gpu connection's server and the front naming its caller, destroyed server first since it
  // refers to the front.
  struct GpuCaller {
    std::unique_ptr<GpuFront> front;
    std::unique_ptr<rpc::Gpu::Server> server;
  };

  base::Executor &executor_;
  Suspendable &device_;
  Gate gate_;
  AmdDisplay *display_ = nullptr;
  std::vector<DisplayCaller> servers_;
  std::vector<GpuCaller> gpuServers_;
};

// Turns callers away when the bring-up stage holding it ends early, so none waits for a GPU that
// will not be served.
struct Refusing {
  Gate &gate;
  bool armed = true;
  ~Refusing() {
    if (armed) {
      gate.open(nullptr);
    }
  }
};

class Driver : public rpc::DriverProvider::Service, public Suspendable {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    if (registers_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    configurationPages_ = base::Pageset(context.paramHandles.registers.release());
    access_ = context.paramHandles.access.take();
    auto told = context.paramHandles.manager.take();
    if (!configurationPages_.valid() || !told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    managerTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                            rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<rpc::DeviceManager::Client>(*managerTransport_);
    managerTransport_->start();

    const char *reason = nullptr;
    try {
      configuration_ = mapConfiguration(description);
      if (!identify(configuration_, reason) || !(co_await mapRegisters(reason))) {
        base::logWarning("Declining %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name_.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The display first, from what firmware left running, so that the screen does not wait for
    // the GPU and survives its bring-up failing. Without it the device is declined, and the
    // firmware framebuffer driver shows the screen instead.
    report();
    mapCarveOut();
    if (!startDisplay(reason)) {
      base::logWarning("Declining %s: %s.", name_.c_str(), reason);
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The GPU is presented now, before bring-up decides whether it is served, so that it appears
    // with the display; until then its callers wait at the gate.
    auto pair = base::Channel::create();
    providerServer_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    providerServer_->start();
    context.handles.provider = std::move(pair.second);
    context.results().initPresents(1).set(0, "gpu");
    context.reply();
    executor_.spawn(bringUp());
    if (base::commandLineOption(kCycleOption) == "1") {
      executor_.spawn(cycle());
    }
    co_return;
  }

  // Before a suspend: clients' work finished and held, the panel switched off as amdgpu does
  // before a suspend, and the engines stopped. Refused if the panel could not be brought back.
  base::Async<bool> suspendDevice() override {
    if (!panel_ || panel_->dark()) {
      base::logWarning("Refusing to suspend %s: the display could not be lit again (%s).",
                       name_.c_str(), panelWhy_.c_str());
      co_return false;
    }
    co_await callers_.gate().untilDecided();
    while (resetAsked_ || resetting_) {
      co_await resetDone_;
    }
    base::logInfo("Suspending %s.", name_.c_str());
    base::logSync();

    holdClients();
    co_await drain();
    {
      auto held = co_await panelPower_.lock();
      co_await stopDevice();
    }
    suspended_ = true;
    base::logInfo("Suspended %s.", name_.c_str());
    co_return true;
  }

  // After waking, which removed the GPU's power: everything startDevice starts, then the held work
  // let through.
  base::Async<bool> resumeDevice() override { return resume(true); }

private:
  // resumeDevice, or with `powerLost` false, amdgpucycle=1's resume with the power kept, after
  // which power saving stays off as after a reset (startPowerSaving).
  base::Async<bool> resume(bool powerLost) {
    if (!suspended_) {
      co_return true;
    }
    suspended_ = false;
    keptPower_ = !powerLost;
    base::logInfo("Resuming %s.", name_.c_str());
    base::logSync();
    auto started = std::chrono::steady_clock::now();

    auto held = co_await panelPower_.lock();
    auto restarted = co_await startDevice(false);
    panelOff_ = false;
    if (restarted.lost) {
      base::logWarning("%zu submissions had not completed before the suspend; their contexts are "
                       "lost.",
                       restarted.lost);
    }
    releaseClients();

    base::logInfo("Resumed %s in %lld ms%s%s.", name_.c_str(),
                  static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - started)
                                             .count()),
                  restarted.lit ? "" : "; the panel did not light",
                  restarted.engines ? "" : "; the engines did not start");
    co_return restarted.lit;
  }

  // Whatever would reach the engines waits: clients' calls, and the kernel rings' submissions.
  void holdClients() {
    if (server_) {
      server_->hold();
    }
    for (auto *submitter : submitters()) {
      submitter->hold();
    }
  }

  void releaseClients() {
    for (auto *submitter : submitters()) {
      submitter->release();
    }
    if (server_) {
      server_->release();
    }
  }

  // What a suspend does once clients are held, and a reset before the SMU resets the engines: the
  // video engine stopped and powered down, as vcn_v1_0_suspend does whatever the idle timer had
  // left, the pipe blanked and the panel switched off as amdgpu's display core drops the stream,
  // then the engines stopped and the PSP's ring taken back. Always true.
  base::Async<bool> stopDevice() {
    sleepVideo();

    if (display_) {
      co_await display_->suspend();
    }
    co_await presenter_->suspend();
    if (backlight_) {
      backlight_->suspend();
    }
    co_await panel_->powerDown();

    if (gfxOff_) {
      gfxOff_->suspend();
    }
    if (gfx_) {
      // amdgpu_device_ip_suspend_phase1 ungates clock gating before the engines stop. Left on, a
      // wake that kept power (amdgpucycle=1) restarts the RLC and loads the CP's firmware with
      // medium-grain gating already active, unlike at bind.
      if (clockGating_ && !gfx_->disableClockGating()) {
        base::logWarning("The RLC did not leave clock gating.");
      }
      clockGating_ = false;
      if (!gfx_->disablePowerGating()) {
        base::logWarning("The RLC was not in safe mode when its power gating was turned off.");
      }
      // gfx_v9_0_hw_fini disables the compute queues before the CP halts, so the MECs do not go
      // back to one when they start again; a reset otherwise left the faulted check's queue active.
      for (auto *queue : computeQueues()) {
        queue->stop();
      }
      gfx_->stop();
    }
    // Ungated after the graphics engine, as amdgpu orders it, and before a reset turns the hubs off
    // and starts them again.
    socGating_.disable();
    if (ih_) {
      ih_->stop();
    }
    if (pspStarted_) {
      if (!psp().destroyRing()) {
        base::logWarning("The PSP did not give up its ring.");
      }
    }
    co_return true;
  }

  // What startDevice brought back: whether the panel lit and the engines passed their checks, and
  // how many submissions the rings had not finished, whose contexts are lost.
  struct Restarted {
    bool lit = false;
    bool engines = true;
    size_t lost = 0;
  };

  // After waking, which removed the GPU's power, or a reset: what the rings had not finished
  // dropped, the chip posted, then the PSP, its firmware and the memory hub, then interrupts, then
  // the panel lit and the pipe shown again, then the graphics and compute engines and the clients'
  // address spaces, and the rings restarted empty. Each part is what bring-up got to; a part that
  // fails is logged and the rest still run. Clients stay held.
  base::Async<Restarted> startDevice(bool afterReset) {
    const char *after = afterReset ? "after the reset" : "after waking";
    Restarted restarted;

    // Before any ring starts again, since a restarted ring's fence reads as if all it was given had
    // completed, and the checks below raise the interrupts that retire.
    for (auto *submitter : submitters()) {
      restarted.lost += submitter->drop();
    }

    // amdgpu_device_resume posts the chip first: losing power leaves the memory controller's view
    // of the frame buffer at its reset value, and the PSP refuses its ring until the video BIOS has
    // run. amdgpu_device_reinit_after_reset posts it after every reset, whatever the scratch says.
    if (!panel_->initializeChip(afterReset)) {
      base::logError("The video BIOS could not initialize the chip %s.", after);
    }
    auto memory = frameBuffer();
    auto found = readFrameBuffer();
    if ((found.gpu != memory.gpu) || (found.physical != memory.physical) ||
        (found.size != memory.size)) {
      base::logError("%s the frame buffer reads %llu MB at GPU %llx, physical %llx; it was at GPU "
                     "%llx, physical %llx.",
                     afterReset ? "After the reset" : "After waking",
                     static_cast<unsigned long long>(found.size >> 20),
                     static_cast<unsigned long long>(found.gpu),
                     static_cast<unsigned long long>(found.physical),
                     static_cast<unsigned long long>(memory.gpu),
                     static_cast<unsigned long long>(memory.physical));
    }
    auto work = memory.size - kTmrSize - kWorkSize;
    auto &engines = restarted.engines;
    if (pspStarted_) {
      auto ring = psp();
      engines = startPspRing(ring, true) && loadFirmware(ring, work);
    }
    // Whether the SMU keeps SDMA powered down through a suspend to RAM is not known, so once the
    // PSP has given it its firmware again it is powered down again, as amdgpu's suspend leaves it.
    // After a reset, which the SMU itself carries out, this repeats a message it has acted on.
    if (sdmaPoweredDown_) {
      (void)sendPowerDownSdma(after);
    }
    // The display reaches memory through the MMHUB, so it is set up whatever the PSP did, and with
    // it every client's VMID, which the video engine reaches memory through.
    if (hub_ && !startMmhub(work)) {
      engines = false;
    } else if (hub_ && !hub_->restoreContexts()) {
      base::logError("The MMHUB did not acknowledge the contexts' flushes %s.", after);
    }
    applyClockLimits(after);
    if (ih_) {
      const char *reason = nullptr;
      volatile uint8_t *bars[6] = {};
      bars[kRegisterBar] = registers_;
      if (!pci_.programOneVector(bars, messageAddress_, messageData_, reason)) {
        base::logError("Could not program %s's interrupt %s: %s.", name_.c_str(), after, reason);
      }
      ih_->start(carveOut(work_ + kDefaultPageOffset, kPspPage));
    }

    // The panel lit again as after starting with the lid closed, left blanked for the Presenter.
    // The Presenter is let go even if the panel did not light, so blanking and presenting do not
    // wait for it forever.
    if (co_await panel_->restoreEngine()) {
      auto plan = panelPlan();
      restarted.lit = plan.bandwidth.supported &&
                      co_await lightPanel(std::move(plan), presenter_->mode(), false);
    }
    co_await presenter_->resume();
    if (restarted.lit) {
      co_await panel_->lightBacklight(true);
    }
    if (backlight_) {
      backlight_->restore();
    }
    // A display may have come or gone meanwhile, and the pins lost their settings. Those lit
    // before are lit again if they are still there, once the pins read what is connected.
    if (connectors_) {
      connectors_->restore();
      auto timer = base::Timer::create();
      timer.setAfter(Connectors::kSettle);
      (void)co_await base::Awaitable(executor_, timer.handle());
      if (connectors_->detect() && display_) {
        display_->changed();
      }
    }
    if (display_) {
      co_await display_->resume();
    }

    if (engines && gfx_) {
      engines = startGraphics();
      if (engines) {
        gfx_->enableInterrupts();
        // The fences bind checked, each a RELEASE_MEM with its cache actions and end-of-pipe
        // interrupt, so a ring that cannot finish one shows before a client's work does.
        auto &gfx = *gfx_;
        engines = co_await checkRounds(
            "the CP", "end-of-pipe interrupt", endOfPipes_, [&gfx] { return gfx.signal(); },
            [&gfx](uint32_t value) { return gfx.signalled(value); },
            [this, &gfx] { reportGraphics(gfx); });
      }
      if (engines && !gfxHub_->restoreContexts()) {
        base::logError("The GFXHUB did not acknowledge the contexts' flushes %s.", after);
      }
    }
    if (engines && compute_) {
      compute_->start();
      computeWavesKilled_ = false;
      compute_->enableInterrupts();
      if (computePolling_) {
        compute_->enablePolling();
      }
    }
    for (auto *submitter : submitters()) {
      restarted.lost += submitter->restarted();
    }
    if (engines && server_) {
      startPowerSaving();
    }
    co_return restarted;
  }

  // Brings a hung GPU back as amdgpu_device_gpu_recover does on Picasso, where
  // soc15_asic_reset_method chooses a mode2 reset: what a suspend stops, without waiting for the
  // rings, then the SMU's DeviceDriverReset, then what waking starts, with the chip posted again.
  // Contexts with work on any ring are lost, since the reset drops it; the rest go on, their memory
  // and page tables untouched. Not while suspended, since waking restarts the rings anyway. False,
  // with every context lost and no more made, if the chip is not one amdgpu resets, the display
  // cannot be lit again afterwards, the engines did not come back, or this is more than
  // kDeviceResetLimit resets in kResetWindow. `culprit`, the client whose work the ring was stuck
  // on, is blamed: after more than kResetLimit resets in kResetWindow blamed on its program, the
  // program is no longer served. See Resetting the GPU in the README.
  base::Async<bool> reset(std::string why, std::optional<Client> culprit) {
    if (resetting_ || suspended_) {
      co_return false;
    }
    if (!variant().resets) {
      base::logError("%s needs a reset (%s), but amdgpu does not reset a %s.", name_.c_str(),
                     why.c_str(), variant().name);
      stopServing("it cannot be reset");
      co_return false;
    }
    if (!panel_ || panel_->dark()) {
      base::logError("%s needs a reset (%s), but could not light the display after one (%s).",
                     name_.c_str(), why.c_str(), panelWhy_.c_str());
      stopServing("it cannot be reset");
      co_return false;
    }
    // An engine that answers no register is powered off behind the SMU's back, and on the laptop a
    // write to one then hung the machine; the display goes on without it.
    if (gfx_ && (read(kGrbmStatus) == 0xffffffff)) {
      base::logError("%s needs a reset (%s), but its graphics engine answers no register.",
                     name_.c_str(), why.c_str());
      stopServing("its graphics engine answers no register");
      co_return false;
    }
    resetting_ = true;
    auto started = std::chrono::steady_clock::now();
    std::erase_if(resets_,
                  [started](const Reset &past) { return started - past.at > kResetWindow; });
    auto blamed = (culprit && !culprit->application.empty()) ? culprit->application : std::string();
    resets_.push_back({started, blamed});
    auto tooMany = resets_.size() > kDeviceResetLimit;
    auto blamedResets = static_cast<size_t>(
        std::count_if(resets_.begin(), resets_.end(),
                      [&blamed](const Reset &past) { return past.application == blamed; }));
    auto barring = !blamed.empty() && (blamedResets > kResetLimit);
    ++resetCount_;
    base::logError("Resetting %s (reset %llu since boot): %s%s%s.", name_.c_str(),
                   static_cast<unsigned long long>(resetCount_), why.c_str(),
                   blamed.empty() ? "" : ", by ", blamed.c_str());
    reportReset("Before the reset:");
    base::logSync();

    holdClients();
    auto held = co_await panelPower_.lock();
    co_await stopDevice();

    // gmc_v9_0_hw_fini's gart_disable, so neither hub keeps a translation or request across the
    // reset; startDevice sets both up again.
    for (auto *hub : {&gfxHub_, &hub_}) {
      if (*hub) {
        (*hub)->disable();
      }
    }

    // gfx_v9_0_soft_reset, which amdgpu tries before a whole reset: the SMU's mode 2 reset alone
    // left the graphics engines as they were on the laptop, the first MEC still busy. The faults
    // the hubs recorded are cleared after it, so one recorded later is the restart's.
    if (gfx_) {
      base::logInfo("Resetting the graphics engines through GRBM_SOFT_RESET.");
      base::logSync();
      gfx_->softReset();
      for (auto *queue : computeQueues()) {
        queue->forget();
      }
      reportReset("After GRBM_SOFT_RESET and the queues' registers put back:");
    }
    for (auto *hub : {&gfxHub_, &hub_}) {
      if (*hub) {
        (*hub)->clearFault();
      }
    }

    base::logInfo("Sending the SMU DeviceDriverReset (mode 2).");
    base::logSync();
    Smu smu(mmio_);
    auto sent = std::chrono::steady_clock::now();
    auto answer = smu.send(smu10::kDeviceDriverReset, smu10::kResetMode2);
    // The mailbox gives up after amdgpu's 100 ms, which a reset may outlast, and nothing should
    // touch the chip before the SMU has answered.
    while (!answer.response && (std::chrono::steady_clock::now() - sent < kResetAnswerTimeout)) {
      usleep(1000);
      answer.response = mmio_.read(kMp1C2pMsg90);
    }
    auto answeredIn = static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                 std::chrono::steady_clock::now() - sent)
                                                 .count());
    if (answer.ok()) {
      base::logInfo("The SMU reset the GPU in %lld us.", answeredIn);
    } else {
      base::logError("The SMU answered DeviceDriverReset with %s (%x) after %lld us; starting "
                     "the engines again anyway.",
                     Smu::describe(answer.response), answer.response, answeredIn);
    }
    reportReset("After the SMU's reset:");
    base::logSync();

    keptPower_ = true;
    auto restarted = co_await startDevice(true);
    panelOff_ = false;
    resetting_ = false;
    resetDone_.notify();
    auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count();
    if (!restarted.engines) {
      base::logError("Reset %s in %lld ms, but its engines did not start again.", name_.c_str(),
                     static_cast<long long>(took));
      stopServing("its engines did not start after a reset");
      co_return false;
    }
    base::logWarning("Reset %s in %lld ms%s; %zu unfinished submissions were dropped and their "
                     "contexts lost.",
                     name_.c_str(), static_cast<long long>(took),
                     restarted.lit ? "" : ", but the panel did not light", restarted.lost);
    if (tooMany) {
      stopServing("it needed more than eight resets in a minute");
      co_return false;
    }
    if (barring && server_) {
      server_->bar(blamed, "its work needed more than three resets in a minute");
    }
    releaseClients();
    co_return true;
  }

  // Starts a reset unless one is already asked for or under way. Tasks start later, so the request
  // is noted now, or a burst of IH entries would queue a reset each.
  // `culprit` is the context whose work the hung ring was stuck on, if known, which is blamed.
  void requestReset(std::string why, const Context *culprit) {
    if (resetAsked_ || resetting_ || suspended_) {
      return;
    }
    resetAsked_ = true;
    auto client = (culprit && server_) ? server_->clientOf(*culprit) : std::nullopt;
    executor_.spawn(recover(std::move(why), std::move(client)));
  }

  base::Task recover(std::string why, std::optional<Client> culprit) {
    resetAsked_ = false;
    (void)co_await reset(std::move(why), std::move(culprit));
    resetDone_.notify();
  }

  // After a reset that did not bring the engines back, or too many: every context is lost and no
  // more are made, so clients turn to the CPU. The display goes on showing what it is given. The
  // kernel rings stay held.
  void stopServing(const char *why) {
    base::logError("Not serving %s's GPU any more: %s.", name_.c_str(), why);
    if (server_) {
      server_->fail();
    }
  }

  // Where the chip stands around a reset: the frame buffer's location, the graphics engine's status
  // and control registers, the first MEC and its translation cache's fault, the PSP's and SMU's
  // message registers, and each compute queue.
  void reportReset(const char *when) const {
    base::logInfo("%s", when);
    for (const auto *reg :
         {&kMcVmFbLocationBase, &kMcVmFbLocationTop, &kGbAddrConfig, &kGrbmStatus, &kGrbmStatus2,
          &kCpMeCntl, &kCpMecCntl, &kRlcCntl, &kGcCpMec1InstrPntr, &kGcCpcUtcl1Status,
          &kGcRlcCgttMgcgOverride, &kGcRlcCgcgCglsCtrl, &kGcRlcCgcgCglsCtrl3d, &kGcCpMemSlpCntl,
          &kGcCpRbWptrPollCntl, &kGcRlcPgCntl, &kGcCpIntCntlRing0, &kMp0C2pMsg81, &kMp1C2pMsg90}) {
      dump(*reg);
    }
    for (const auto *hub : {&gfxHub_, &hub_}) {
      if (*hub) {
        auto fault = (*hub)->lastFault();
        base::logInfo("  %s fault status %08x at GPU %llx", (*hub)->registers().name, fault.status,
                      static_cast<unsigned long long>(fault.address));
      }
    }
    for (const auto &[name, queue] :
         {std::pair{"compute queue", &compute_}, std::pair{"check's VMID 1 queue", &translated_},
          std::pair{"kernel interface queue", &kiq_}}) {
      if (*queue) {
        base::logInfo("  The %s:", name);
        reportComputeState(**queue, false);
        reportQueueChanges(**queue, false);
      }
    }
  }

  // The HQD registers that differ from what the queue's first start found.
  void reportQueueChanges(const ComputeQueue &queue, bool error) const {
    auto log = error ? base::logError : base::logInfo;
    queue.changedSinceBoot([log](const char *name, uint32_t now, uint32_t boot) {
      log("    %-30s %08x, at bind %08x", name, now, boot);
    });
  }

  // The compute queues started so far: clients', the check's in VMID 1, and the kernel interface
  // queue.
  std::vector<ComputeQueue *> computeQueues() {
    std::vector<ComputeQueue *> all;
    for (auto *queue : {&compute_, &translated_, &kiq_}) {
      if (*queue) {
        all.push_back(&**queue);
      }
    }
    return all;
  }

  // Serves Display for the first pipe's scanout, if it is one the driver can show.
  bool startDisplay(const char *&reason) {
    if (!carveOut_) {
      reason = "the carve-out is not mapped";
      return false;
    }
    auto memory = frameBuffer();
    auto scanout = Scanout::read(mmio_, memory.gpu, memory.size, reason);
    if (!scanout) {
      return false;
    }
    presenter_ = std::make_unique<Presenter>(executor_, mmio_, 0);
    // The DP DTO's phase is the pixel clock in Hz, as panel.cpp reads it.
    presenter_->start(*scanout, mmio_.read(kDpDto0Phase) / 1000);
    backlight_ = Backlight::take(mmio_);
    panelOutput_ =
        std::make_unique<PanelOutput>(*presenter_, carveOut_ + (scanout->address - memory.gpu),
                                      backlight_ ? &*backlight_ : nullptr);
    if (base::commandLineOption(kPanelOffOption) != "0") {
      panelOutput_->onSwitch([this](bool on) { return switchPanel(on); });
    }
    display_ = std::make_unique<AmdDisplay>(executor_, *presenter_, *panelOutput_, callers_);
    callers_.show(*display_);
    giveCursorMemory();
    base::logInfo("Showing the first pipe's %ux%u surface at GPU %llx, %u pixels to a row.",
                  scanout->width, scanout->height,
                  static_cast<unsigned long long>(scanout->address), scanout->pitch);
    return true;
  }

  // Memory for the cursor's images, once the display and the heap both exist. Without it the
  // display answers kNoCall for the cursor, and the compositor draws its own.
  void giveCursorMemory() {
    if (!presenter_ || !heap_ || presenter_->hasCursor()) {
      return;
    }
    if (auto memory = heap_->allocate(Presenter::kCursorMemory, kCursorBytes)) {
      presenter_->giveCursorMemory(*memory);
    } else {
      base::logWarning("No frame buffer memory for the hardware cursor's images.");
    }
  }

  // Lights the connectors' displays, once the heap, the video BIOS and the lit panel are all there,
  // which the panel's clocks are taken from. Without them the display answers kNoCall for lighting
  // one.
  void startLighting() {
    if (lighting_ || !heap_ || !bios_ || !panel_ || panel_->dark() || !display_) {
      return;
    }
    lighting_ = std::make_unique<PipeLighting>(executor_, mmio_, *bios_, *heap_, clockLevels_,
                                               panel_->pixelClockKhz(), panel_->displayClockMhz(),
                                               panel_->dpReferenceHz());
    display_->attachLighting(*lighting_);
  }

  // Reads the video BIOS from ACPI's VFCT table and learns from it and the panel what lighting the
  // panel again after a suspend takes. Without it the driver refuses to suspend.
  base::Async<bool> attachPanel() {
    auto channel = co_await drivers::openFirmware(executor_);
    if (!channel.valid()) {
      panelWhy_ = "there is no ACPI service to read the video BIOS from";
      base::logWarning("%s cannot suspend: %s.", name_.c_str(), panelWhy_.c_str());
      co_return false;
    }
    std::vector<uint8_t> vfct;
    {
      base::rpc::Client transport(executor_, std::move(channel), rpc::Acpi::kInterfaceId);
      rpc::Acpi::Client acpi(transport);
      transport.start();
      auto request = acpi.tableRequest();
      request.setSignature("VFCT");
      request.setInstance(1);
      auto answer = co_await request.send();
      if (answer.ok()) {
        auto size = static_cast<size_t>(answer.results().getSize());
        auto rounded = alignUp(size, kPageSize);
        base::Pageset pages(answer.handles.pages.release());
        auto mapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
        auto *bytes = reinterpret_cast<const uint8_t *>(mapping.map(
            pages, rounded, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.start()));
        vfct.assign(bytes, bytes + size);
      }
      transport.stop();
    }
    if (vfct.empty()) {
      panelWhy_ = "the firmware has no VFCT table to read the video BIOS from";
      base::logWarning("%s cannot suspend: %s.", name_.c_str(), panelWhy_.c_str());
      co_return false;
    }

    std::string error;
    auto bios = VideoBios::fromVfct(vfct, kAmd, device_, error);
    if (!bios) {
      panelWhy_ = "the video BIOS is unusable: " + error;
      base::logWarning("%s cannot suspend: %s.", name_.c_str(), panelWhy_.c_str());
      co_return false;
    }
    base::logInfo("Video BIOS %s from VFCT, %zu bytes.", bios->atom().partNumber().c_str(),
                  bios->atom().size());
    bios_.emplace(std::move(*bios));
    // amdgpu's display core takes two where the video BIOS gives none.
    clockLevels_.channels = bios_->memoryChannels() ? bios_->memoryChannels() : 2;
    base::logInfo("The video BIOS gives %u memory channel(s).", bios_->memoryChannels());
    std::string pathsWhy;
    displayPaths_ = bios_->displayPaths(mmio_, pathsWhy);
    if (displayPaths_.empty()) {
      base::logWarning("%s found no display connectors besides the panel: %s.", name_.c_str(),
                       pathsWhy.empty() ? "the video BIOS describes none" : pathsWhy.c_str());
    }
    Panel::gateClocks(mmio_);
    panel_ = Panel::attach(executor_, mmio_, *bios_, panelWhy_);
    if (!panel_) {
      base::logWarning("%s cannot suspend: %s.", name_.c_str(), panelWhy_.c_str());
      co_return false;
    }
    if (panel_->dark()) {
      panelWhy_ = "firmware left the panel dark, and it has not been lit since";
      co_return true;
    }
    if (display_ && !panel_->edid().empty()) {
      display_->panelEdid(panel_->edid());
    }
    co_return true;
  }

  // amdgpucycle=1: once bring-up has decided, a suspend and resume of the device alone.
  base::Task cycle() {
    co_await callers_.gate().untilDecided();
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(
        std::chrono::duration_cast<std::chrono::microseconds>(kCycleSettle).count()));
    (void)co_await base::Awaitable(executor_, timer.handle());
    base::logInfo("Suspending and resuming %s as if the machine had slept (%s=1).", name_.c_str(),
                  kCycleOption);
    if (!co_await suspendDevice()) {
      co_return;
    }
    timer.setAfter(std::chrono::microseconds(
        std::chrono::duration_cast<std::chrono::microseconds>(kCycleDark).count()));
    (void)co_await base::Awaitable(executor_, timer.handle());
    co_await resume(false);
  }

  // The kernel rings clients' work runs on, once started, with what the log and Gpu.powerSample
  // call each.
  std::vector<std::pair<const char *, Submitter *>> rings() {
    std::vector<std::pair<const char *, Submitter *>> all;
    if (gfxSubmitter_) {
      all.emplace_back("graphics ring", &*gfxSubmitter_);
    }
    if (computeSubmitter_) {
      all.emplace_back("compute queue", &*computeSubmitter_);
    }
    for (unsigned index = 0; index < kVideoRings; ++index) {
      if (videoSubmitters_[index]) {
        all.emplace_back(kVideoRingNames[index], &*videoSubmitters_[index]);
      }
    }
    return all;
  }
  std::vector<Submitter *> submitters() {
    std::vector<Submitter *> all;
    for (auto [name, submitter] : rings()) {
      all.push_back(submitter);
    }
    return all;
  }

  // Waits up to kDrainTimeout for every submission already given to a ring to complete.
  base::Async<bool> drain() {
    auto timer = base::Timer::create();
    auto deadline = std::chrono::steady_clock::now() + kDrainTimeout;
    auto busy = [this] {
      auto all = submitters();
      return std::any_of(all.begin(), all.end(), [](Submitter *s) { return s->pending() != 0; });
    };
    while (busy() && (std::chrono::steady_clock::now() < deadline)) {
      timer.setAfter(std::chrono::microseconds(10000));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    if (busy()) {
      base::logWarning("Suspending with work still on the kernel rings.");
    }
    co_return true;
  }

  // The PSP's ring and its buffers, where startPsp put them.
  Psp psp() {
    auto work = frameBuffer().size - kTmrSize - kWorkSize;
    return Psp(mmio_, carveOut(work + kRingOffset, kPspPage),
               carveOut(work + kFenceOffset, kPspPage), carveOut(work + kCommandOffset, kPspPage));
  }

  // The GPU behind the display: the SMU, firmware, PSP and interrupts, then the checks that decide
  // whether the gate serves callers.
  base::Task bringUp() {
    co_await attachPanel();
    attachConnectors();
    querySmu();
    readFirmware();
    if (!startPsp()) {
      callers_.gate().open(nullptr);
      co_return;
    }
    const char *reason = nullptr;
    auto memory = frameBuffer();
    if (!(co_await startInterrupts(memory.size - kTmrSize - kWorkSize, reason))) {
      base::logError("Not taking interrupts: %s.", reason);
      callers_.gate().open(nullptr);
    }
    // Once the IH takes their interrupts, so a change from here on is heard.
    if (connectors_ && connectors_->detect() && display_) {
      display_->changed();
    }
    takeFirmwareClock();
    startClockLimits();
    co_await lightDarkPanel();
  }

  // Starting with a laptop's lid closed: the panel firmware left dark lit on the first pipe in
  // place of the monitor firmware lit there, which is then a connector's display like any other,
  // lit on a pipe of its own once the display is configured. The panel is lit in its EDID's mode
  // (Panel::wake) from firmware's scanout, black until the compositor draws, with the schedule
  // the calculation gives it alone; the monitor is put out first. Nothing changes if the panel
  // cannot be read, its mode cannot be fetched, or its surface does not fit in firmware's. False
  // unless the panel lit. See Starting with the lid closed in the README.
  base::Async<bool> lightDarkPanel() {
    auto shown = display_ ? display_->firmwareShown() : std::nullopt;
    auto first = connectors_ ? connectors_->litOnFirstPipe() : std::nullopt;
    if (!panel_ || !panel_->dark() || !shown || !first || (first->identifier != *shown) ||
        !presenter_ || !panelOutput_ || !bios_ || !carveOut_) {
      co_return false;
    }
    const auto &connector = connectors_->all()[*shown - 1];
    base::logInfo("Lighting the panel firmware left dark on the first pipe, in place of %s's "
                  "display.",
                  connector.name.c_str());
    if (!co_await panel_->wake()) {
      panelWhy_ = "firmware left the panel dark, and it could not be lit";
      co_return false;
    }
    const auto &mode = panel_->mode();
    auto firmware = presenter_->mode();
    auto pitch = static_cast<uint32_t>(alignUp(mode.width, kPanelPitchAlignment));
    if (size_t{pitch} * mode.height * 4 > firmware.bytes()) {
      base::logError("Not lighting the dark panel: its %ux%u surface does not fit in firmware's "
                     "%ux%u.",
                     mode.width, mode.height, firmware.width, firmware.height);
      co_await panel_->powerOff();
      panelWhy_ = "firmware left the panel dark, and it could not be lit";
      co_return false;
    }
    auto plan = panelPlan();
    if (!plan.bandwidth.supported) {
      co_await panel_->powerOff();
      panelWhy_ = "firmware left the panel dark, and it could not be lit";
      co_return false;
    }

    co_await presenter_->stop();
    {
      Pipe pipe(executor_, mmio_, *bios_, 0, panel_->displayClockMhz(), panel_->dpReferenceHz());
      co_await pipe.putOutFirmware(connector.path, first->frontEnd, presenter_->pixelClockKhz());
    }
    Scanout surface{mode.width, mode.height, pitch, firmware.address};
    auto lit = co_await lightPanel(std::move(plan), surface, true);
    auto memory = frameBuffer();
    presenter_->start(surface, mode.pixelClockKhz);
    if (!backlight_) {
      backlight_ = Backlight::start(mmio_);
    }
    panelOutput_->showPanel(carveOut_ + (firmware.address - memory.gpu),
                            backlight_ ? &*backlight_ : nullptr);
    if (lit) {
      co_await panel_->lightBacklight(true);
      panelWhy_.clear();
    } else {
      panelWhy_ = "the panel firmware left dark did not light";
    }
    if (!panel_->edid().empty()) {
      display_->panelEdid(panel_->edid());
    }
    startLighting();
    display_->panelShown();
    base::logInfo("The first pipe shows the panel%s; %s's display is a connector's again.",
                  lit ? "" : ", which did not light", connector.name.c_str());
    co_return lit;
  }

  // What the hub needs to fetch the panel in its mode, in each layout (planPipe), beside the
  // display pipe 1 shows if it shows one, logged.
  PipePlan panelPlan() {
    std::vector<FetchedDisplay> displays = {{panel_->mode(), false, SurfaceTiling::kLinear, 0}};
    if (lighting_) {
      if (auto beside = lighting_->shown()) {
        displays.push_back(*beside);
      }
    }
    auto plan = planPipe(displays, 0, clockLevels_);
    if (!plan.bandwidth.supported) {
      base::logError("Not lighting the panel: the hub cannot fetch its mode (%s).",
                     plan.bandwidth.why.c_str());
      return plan;
    }
    if (!plan.tiledWhy.empty()) {
      base::logWarning("The panel: %s; a tiled buffer is fetched to the linear surface's "
                       "deadlines.",
                       plan.tiledWhy.c_str());
    }
    if (!plan.compressedWhy.empty()) {
      base::logWarning("The panel: %s; a compressed buffer is fetched to an uncompressed "
                       "surface's deadlines.",
                       plan.compressedWhy.c_str());
    }
    return plan;
  }

  // The panel lit on the first pipe from nothing in its mode with `plan`, scanning out `surface`
  // (Pipe::lightPanel), and left blanked unless `show`; the first pipe's Presenter is given the
  // plan's deadlines for each layout. False if the pipe did not light.
  base::Async<bool> lightPanel(PipePlan plan, Scanout surface, bool show) {
    auto lit = false;
    {
      Pipe pipe(executor_, mmio_, *bios_, 0, panel_->displayClockMhz(), panel_->dpReferenceHz());
      lit = co_await pipe.lightPanel(*panel_, plan.bandwidth, plan.schedule, surface.address,
                                     surface.pitch, show);
    }
    presenter_->setDeadlines(plan.schedule.hub, std::move(plan.tiledDeadlines),
                             std::move(plan.compressedDeadlines));
    co_return lit;
  }

  // PanelOutput's blank, past the picture and the backlight. Off, the panel is switched off with
  // its timing generator stopped (Panel::switchOff), as amdgpu's display core drops an eDP stream
  // when the screen is put out, and the SMU told how many displays are left lit, as
  // rv1_update_clocks tells it; the Presenter holds flips and the cursor meanwhile. On, it is lit
  // again from nothing as waking lights it, without setting the rest of the engine up again, and
  // left blanked for PanelOutput to unblank. Only the panel the first pipe shows, not while
  // suspending, waking or resetting, and not with paneloff=0 on the boot line. False if nothing
  // changed or it did not light.
  base::Async<bool> switchPanel(bool on) {
    auto held = co_await panelPower_.lock();
    if (!panel_ || panel_->dark() || !presenter_ || !bios_ || suspended_ || resetting_ ||
        (on != panelOff_)) {
      co_return false;
    }
    auto started = std::chrono::steady_clock::now();
    if (!on) {
      co_await presenter_->suspend();
      co_await panel_->switchOff();
      panelOff_ = true;
      auto displays = (lighting_ && lighting_->shown()) ? 1u : 0u;
      Smu smu(mmio_);
      auto answer = smu.send(smu10::kSetDisplayCount, displays);
      if (!answer.ok()) {
        base::logWarning("The SMU answered SetDisplayCount with %s (%x).",
                         Smu::describe(answer.response), answer.response);
      }
      base::logInfo("Switched the panel off behind the blank screen; %u display(s) lit.", displays);
      co_return true;
    }

    auto plan = panelPlan();
    auto lit = plan.bandwidth.supported && panel_->initializeLink() &&
               co_await lightPanel(std::move(plan), presenter_->mode(), false);
    co_await presenter_->resume();
    if (lit) {
      co_await panel_->lightBacklight(true);
    }
    panelOff_ = false;
    auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count();
    if (lit) {
      base::logInfo("Lit the panel again in %lld ms.", static_cast<long long>(took));
    } else {
      base::logError("The panel did not light again after the blank screen (%lld ms).",
                     static_cast<long long>(took));
    }
    co_return lit;
  }

  // The display connectors besides the panel's, from the video BIOS's paths, given to the display
  // to report. Also says which timing generators firmware left running, since only the first one
  // is this driver's.
  void attachConnectors() {
    std::string running;
    for (unsigned instance = 1; instance < 4; ++instance) {
      if (read(at(kOtg0Control, instance, kOtgStride)) & kOtgMasterEnable) {
        running += (running.empty() ? "" : ", ") + std::to_string(instance);
      }
    }
    if (!running.empty()) {
      base::logWarning("Firmware left timing generator %s running besides the first's; this "
                       "driver leaves it alone.",
                       running.c_str());
    }
    if (displayPaths_.empty()) {
      return;
    }
    std::optional<unsigned> panelPin;
    if (panel_) {
      panelPin = panel_->path().hpd;
    }
    connectors_.emplace(mmio_, displayPaths_, panelPin);
    for (const auto &connector : connectors_->all()) {
      char caps[48] = "no encoder capability record";
      if (connector.path.encoderCaps) {
        snprintf(caps, sizeof(caps), "encoder capabilities %08x%s", *connector.path.encoderCaps,
                 connector.path.usbC() ? " (USB-C)" : "");
      }
      base::logInfo("Display connector %s: UNIPHY %c, hot plug pin %u, DDC line %u; %s; "
                    "DisplayPort up to %s; AUX PHY %08x %08x.",
                    connector.name.c_str(), static_cast<char>('A' + connector.path.transmitter),
                    connector.path.hpd + 1, connector.path.aux + 1, caps,
                    dp::Link{connector.path.maxLinkRate(), 4}.describe().c_str(),
                    connector.auxState[0], connector.auxState[1]);
    }
    if (display_) {
      display_->attach(*connectors_);
      // Starting with a laptop's lid closed, firmware lights a monitor on the first pipe and
      // leaves the panel dark, which lightDarkPanel lights there in its place once it can.
      if (auto shown = connectors_->litOnFirstPipe(); shown && (!panel_ || panel_->dark())) {
        const auto &connector = connectors_->all()[shown->identifier - 1];
        base::logWarning("Firmware lit %s's display on the first pipe, not the panel, which is "
                         "dark; output 0 is %s's display.",
                         connector.name.c_str(), connector.name.c_str());
        display_->firmwareShows(shown->identifier);
      }
    }
  }

  // Where firmware lit a monitor on the first pipe, its pixel clock is the PHY's PLL rather than
  // the DP DTO the Presenter started from: the EDID's timing with the generator's totals gives it.
  void takeFirmwareClock() {
    auto shown = display_ ? display_->firmwareShown() : std::nullopt;
    if (!shown || !connectors_ || !presenter_) {
      return;
    }
    const auto &connector = connectors_->all()[*shown - 1];
    TimingRegisters registers;
    registers.horizontalTotal = mmio_.read(kOtg0HTotal);
    registers.horizontalSync = mmio_.read(kOtg0HSyncA);
    registers.horizontalBlank = mmio_.read(kOtg0HBlankStartEnd);
    registers.horizontalSyncNegative = mmio_.read(kOtg0HSyncACntl);
    registers.verticalTotal = mmio_.read(kOtg0VTotal);
    registers.verticalSync = mmio_.read(kOtg0VSyncA);
    registers.verticalBlank = mmio_.read(kOtg0VBlankStartEnd);
    registers.verticalSyncNegative = mmio_.read(kOtg0VSyncACntl);
    auto firmware = timingOf(registers, 0);
    auto edid = display::parseEdid(connector.edid);
    for (const auto &timing : edid ? edid->timings : std::vector<display::Timing>()) {
      if ((timing.width == firmware.width) && (timing.height == firmware.height) &&
          (timing.horizontalTotal == firmware.horizontalTotal) &&
          (timing.verticalTotal == firmware.verticalTotal)) {
        presenter_->setPixelClock(timing.pixelClockKhz);
        base::logInfo("The first pipe shows %ux%u at %u kHz, as %s's EDID gives it.", timing.width,
                      timing.height, timing.pixelClockKhz, connector.name.c_str());
        return;
      }
    }
    base::logWarning("%s's EDID has no timing like the first pipe's %ux%u; its refresh rate is "
                     "taken as the DP DTO gives it.",
                     connector.name.c_str(), firmware.width, firmware.height);
  }

  // A hot plug interrupt's connector, read again once the pump has acknowledged it.
  base::Task hotPlug(unsigned pin) {
    if (connectors_ && connectors_->interrupted(pin) && display_) {
      display_->changed();
    }
    co_return;
  }

  // A DisplayPort sink's short pulse, once the pump has acknowledged it: what is connected read
  // again if a branch device's displays changed, and a lit link that lost its training trained
  // again.
  base::Task shortPulse(unsigned pin) {
    if (!connectors_) {
      co_return;
    }
    auto pulse = connectors_->shortPulse(pin);
    if (display_ && pulse.changed) {
      display_->changed();
    } else if (display_ && pulse.linkLost) {
      display_->linkLost(pulse.identifier);
    }
  }

  // amdgpu's automatic performance level, as its late init sets it: the SMU's clock levels read,
  // and the floors and ceilings they give sent. Whatever the engines did, since the limits are the
  // SMU's alone. Not on SMU firmware older than amdgpu sets them on, nor if the SMU did not answer
  // querySmu.
  void startClockLimits() {
    if (!smuVersion_) {
      return;
    }
    if (smuVersion_ < smu10::kClockLimitsVersion) {
      base::logWarning("Leaving the SMU's clock limits as firmware set them: its firmware is older "
                       "than amdgpu sets them on.");
      return;
    }

    Smu smu(mmio_);
    auto work = frameBuffer().size - kTmrSize - kWorkSize;
    clockLimits_ =
        ClockLimits::read(smu, carveOut(work + kSmuTableOffset, kPspPage),
                          {minGraphicsClock_, maxGraphicsClock_}, Panel::kMinFabricClock);
    clockLevels_.fabric = clockLimits_->fabricLevels;
    clockLevels_.displayController = clockLimits_->displayControllerLevels;
    applyClockLimits("at bind");
  }

  // Sends the automatic level's floors and ceilings, at bind and again after waking or a reset, as
  // amdgpu's resume does. Nothing before startClockLimits has read them.
  void applyClockLimits(const char *when) {
    if (!clockLimits_) {
      return;
    }
    auto refused = clockLimits_->apply(Smu(mmio_));
    base::logInfo("Gave the SMU its automatic clock limits %s: %s%s.", when,
                  clockLimits_->describe().c_str(), refused ? "; it did not take every one" : "");
  }

  // Flips the first pipe to the surface it already shows, as amdgpu does when it first programs
  // the plane. Nothing on the screen changes, but the flip still waits for vertical sync and raises
  // its interrupt, which presenting through Gpu relies on; see The display engine in the README.
  // True if the interrupt arrived.
  base::Async<bool> checkFlip() {
    // Cleared first, so a status left from before cannot stand in for this flip's interrupt.
    mmio_.modify(kHubp0FlipInterrupt, 0, kFlipInterruptClear);
    mmio_.modify(kHubp0FlipInterrupt, 0, kFlipInterruptEnable);
    auto high = read(kHubp0SurfaceAddressHigh);
    auto low = read(kHubp0SurfaceAddress);
    auto before = flips_.count;
    base::logInfo("Flipping the first pipe to the surface it shows, at GPU %llx.",
                  static_cast<unsigned long long>((uint64_t{high} << 32) | low));
    base::logSync();

    auto submitted = std::chrono::steady_clock::now();
    mmio_.write(kHubp0SurfaceAddressHigh, high);
    mmio_.write(kHubp0SurfaceAddress, low);
    auto pendingAfterWrite = (read(kHubp0FlipControl) & kFlipPending) != 0;

    auto timer = base::Timer::create();
    std::optional<std::chrono::steady_clock::time_point> cleared;
    auto deadline = submitted + kFlipTimeout;
    while (std::chrono::steady_clock::now() < deadline) {
      if (!cleared && !(read(kHubp0FlipControl) & kFlipPending)) {
        cleared = std::chrono::steady_clock::now();
      }
      if (cleared && (flips_.count != before)) {
        break;
      }
      timer.setAfter(std::chrono::microseconds(kInterruptPollMicroseconds));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }

    auto micros = [submitted](std::chrono::steady_clock::time_point at) {
      return static_cast<long long>(
          std::chrono::duration_cast<std::chrono::microseconds>(at - submitted).count());
    };
    auto arrived = flips_.count != before;
    base::logInfo("  The flip was %spending after the write; it completed %s%lld us later "
                  "(polled every millisecond); its interrupt %s%lld us after the write.",
                  pendingAfterWrite ? "" : "not ", cleared ? "" : "not within ",
                  cleared ? micros(*cleared) : micros(deadline),
                  arrived ? "arrived " : "did not arrive within ",
                  arrived ? micros(flips_.last) : micros(deadline));
    dump(kHubp0FlipControl);
    dump(kHubp0FlipInterrupt);
    co_return arrived;
  }

  volatile uint8_t *mapConfiguration(::Device::Reader description) {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = alignUp(extent, kPageSize);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped = configurationMapping_.map(
        configurationPages_, rounded, MemoryPermissions::kReadWrite,
        MemoryCache::kStrongUncacheable, 0, configurationMapping_.start());
    return reinterpret_cast<volatile uint8_t *>(mapped) + description.getRegisterOffset();
  }

  bool identify(const volatile uint8_t *configuration, const char *&reason) {
    auto vendor = *reinterpret_cast<const volatile uint16_t *>(configuration + kVendorId);
    device_ = *reinterpret_cast<const volatile uint16_t *>(configuration + kDeviceId);
    pciRevision_ = configuration[kRevisionId];
    if (vendor != kAmd) {
      reason = "not an AMD function";
      return false;
    }

    for (const auto &chip : kChips) {
      if (chip.device == device_) {
        chip_ = &chip;
        return true;
      }
    }

    reason = "no register layout is known for this device";
    return false;
  }

  base::Async<bool> mapRegisters(const char *&reason) {

    auto request = manager_->regionRequest();
    request.setIndex(1 + kRegisterBar);
    auto response = co_await request.send();
    if (!response.ok() || !response.results().getSize()) {
      reason = "its register BAR was not published";
      co_return false;
    }

    auto offset = static_cast<size_t>(response.results().getOffset());
    registerSize_ = static_cast<size_t>(response.results().getSize());
    auto rounded = alignUp(offset + registerSize_, kPageSize);
    registerPages_ = base::Pageset(response.handles.pages.release());
    registerMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped =
        registerMapping_.map(registerPages_, rounded, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, registerMapping_.start());
    registers_ = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
    mmio_ = Mmio(registers_, registerSize_, *chip_->bases);
    co_return true;
  }

  uint32_t read(const Register &reg) const { return mmio_.read(reg); }

  void dump(const Register &reg) const { base::logInfo("  %-24s %08x", reg.name, read(reg)); }

  // Reads and checks the firmware the PSP will load, logging each version. Nothing is loaded yet.
  void readFirmware() {
    std::string prefix = variant().firmware;
    std::vector<std::string> names(std::begin(kFirmwareNames), std::end(kFirmwareNames));
    names.push_back(((prefix == "picasso") && isAm4Picasso(pciRevision_)) ? "rlc_am4" : "rlc");

    std::string versions;
    for (const auto &name : names) {
      auto firmware = Firmware::read(prefix, name);
      if (!firmware.valid()) {
        base::logError("Not using %s: %s.", firmware.path().c_str(), firmware.error().c_str());
        firmware_.clear();
        return;
      }

      char entry[64];
      snprintf(entry, sizeof(entry), "%s%s %x", versions.empty() ? "" : ", ", name.c_str(),
               firmware.version());
      versions += entry;
      firmware_.emplace_back(name, std::move(firmware));
    }

    base::logInfo("Firmware from %s: %s.", kFirmwareDirectory, versions.c_str());

    // The video engine's, which the rest of the GPU does without.
    auto video = Firmware::read(prefix, "vcn");
    if (!video.valid()) {
      base::logWarning("No video engine: not using %s: %s.", video.path().c_str(),
                       video.error().c_str());
      return;
    }
    // amdgpu_vcn_sw_init's decoding of the version, whose newer form has a nonzero encoder major
    // version in bits 20-23.
    auto version = video.version();
    if ((version >> 20) & 0xf) {
      base::logInfo("Video firmware %x: encoder %u.%u, decoder %u, revision %u.", version,
                    (version >> 20) & 0xf, (version >> 12) & 0xff, (version >> 24) & 0xf,
                    version & 0xfff);
    } else {
      base::logInfo("Video firmware %x.", version);
    }
    firmware_.emplace_back("vcn", std::move(video));
  }

  // Maps the frame buffer carve-out write-combining, as amdgpu maps the GPU's memory for the CPU,
  // then checks one write reads back. The check saves and restores what it overwrites, at an offset
  // nothing uses yet; see kCarveOutProbe.
  void mapCarveOut() {
    auto memory = frameBuffer();
    if (memory.size <= kCarveOutProbe + kProbeBytes) {
      base::logError("The carve-out is %llu MB, too small to check at %llu MB.",
                     static_cast<unsigned long long>(memory.size >> 20),
                     static_cast<unsigned long long>(kCarveOutProbe >> 20));
      return;
    }

    try {
      carveOutPages_ =
          base::Pageset::createPhysical(base::systemHandle(), memory.physical, memory.size);
      carveOutMapping_ = base::Vmar::reserve(kCurrentAddressSpace, memory.size);
      carveOut_ = reinterpret_cast<volatile uint8_t *>(
          carveOutMapping_.map(carveOutPages_, memory.size, MemoryPermissions::kReadWrite,
                               MemoryCache::kWriteCombining, 0, carveOutMapping_.start()));
    } catch (const std::exception &thrown) {
      base::logError("Could not map the carve-out: %s.", thrown.what());
      return;
    }

    auto *probe = const_cast<uint8_t *>(carveOut_ + kCarveOutProbe);
    uint8_t saved[kProbeBytes];
    uint8_t pattern[kProbeBytes];
    uint8_t back[kProbeBytes];
    for (size_t i = 0; i < kProbeBytes; ++i) {
      pattern[i] = static_cast<uint8_t>(0xa5 ^ i);
    }

    memcpy(saved, probe, kProbeBytes);
    memcpy(probe, pattern, kProbeBytes);
    publish();
    memcpy(back, probe, kProbeBytes);
    memcpy(probe, saved, kProbeBytes);
    publish();

    base::logInfo("Mapped the %llu MB carve-out write-combining; a write at %llu MB %s.",
                  static_cast<unsigned long long>(memory.size >> 20),
                  static_cast<unsigned long long>(kCarveOutProbe >> 20),
                  memcmp(back, pattern, kProbeBytes) ? "did not read back" : "read back");
  }

  // Part of the carve-out, as the CPU, the GPU and physical memory address it.
  CarveOutRange carveOut(uint64_t offset, size_t size) const {
    auto memory = frameBuffer();
    return {carveOut_ + offset, memory.gpu + offset, memory.physical + offset, size};
  }

  // Gives the PSP its ring and reserves its trusted region, the first two things amdgpu asks of it.
  // No firmware is loaded yet. The memory hubs are reported first, since amdgpu programs them
  // before this and this driver does not: every address here is in the frame buffer, which firmware
  // already placed.
  // True if SDMA ran, so interrupts can be tried.
  bool startPsp() {
    if (!carveOut_) {
      return false;
    }

    base::logInfo("Memory hubs as firmware left them:");
    for (const auto *reg :
         {&kGcSystemApertureLow, &kGcSystemApertureHigh, &kGcMxL1TlbCntl, &kGcVmL2Cntl,
          &kGcVmContext0Cntl, &kGcInvalidateEng0RangeLo, &kGcInvalidateEng0RangeHi,
          &kMmSystemApertureLow, &kMmSystemApertureHigh, &kMmMxL1TlbCntl, &kMmVmL2Cntl,
          &kMmVmContext0Cntl, &kMmInvalidateEng0RangeLo, &kMmInvalidateEng0RangeHi}) {
      dump(*reg);
    }

    auto memory = frameBuffer();
    auto work = memory.size - kTmrSize - kWorkSize;
    auto ring = psp();
    if (!startPspRing(ring, false)) {
      return false;
    }
    pspStarted_ = true;
    return loadFirmware(ring, work) && startSdma(work);
  }

  // Gives the PSP its ring and reserves its trusted region. After a resume without the power going,
  // as amdgpucycle=1 does, the PSP may still hold the region; a refused SETUP_TMR is then only
  // logged.
  bool startPspRing(Psp &psp, bool resuming) {
    auto memory = frameBuffer();
    auto ring = carveOut(memory.size - kTmrSize - kWorkSize + kRingOffset, kPspPage);
    base::logInfo("Creating the PSP's ring at GPU %llx.",
                  static_cast<unsigned long long>(ring.gpu));
    base::logSync();
    std::string error;
    if (!psp.createRing(error)) {
      base::logError("The PSP did not accept its ring: %s.", error.c_str());
      return false;
    }

    auto tmr = carveOut(memory.size - kTmrSize, kTmrSize);
    base::logInfo("The PSP accepted its ring. Reserving %llu MB at GPU %llx (physical %llx) as its "
                  "trusted region.",
                  static_cast<unsigned long long>(kTmrSize >> 20),
                  static_cast<unsigned long long>(tmr.gpu),
                  static_cast<unsigned long long>(tmr.physical));
    base::logSync();
    auto result = psp.setupTmr(tmr);
    if (!result.completed) {
      base::logError("The PSP did not complete SETUP_TMR; its status reads %x.", result.status);
      return false;
    }
    if (result.status) {
      if (!resuming) {
        base::logError("The PSP refused SETUP_TMR with status %x.", result.status);
        return false;
      }
      base::logWarning("The PSP refused SETUP_TMR with status %x, keeping the region it had; "
                       "loading firmware into that.",
                       result.status);
    }

    base::logInfo("The PSP set up its trusted region.");
    return true;
  }

  // The MMHUB's VMID 0, which SDMA, the IH and the display engine reach memory through, as
  // mmhub_v1_0.c sets it up. False if the hub does not acknowledge its flush.
  bool startMmhub(uint64_t work) {
    auto memory = frameBuffer();
    auto pageTable = carveOut(work + kPageTableOffset, kPspPage);
    auto defaultPage = carveOut(work + kDefaultPageOffset, kPspPage);
    memset(const_cast<uint8_t *>(pageTable.cpu), 0, pageTable.size);
    memset(const_cast<uint8_t *>(defaultPage.cpu), 0, defaultPage.size);
    publish();

    base::logInfo("Enabling the MMHUB's system aperture over GPU %llx-%llx.",
                  static_cast<unsigned long long>(memory.gpu),
                  static_cast<unsigned long long>(memory.gpu + memory.size - 1));
    base::logSync();
    if (!hub_) {
      hub_.emplace(mmio_, kMmhub);
    }
    hub_->enableSystemDomain(memory.gpu, memory.gpu + memory.size - 1, pageTable, defaultPage,
                             &variant() == &kRaven2);
    if (!hub_->flush()) {
      base::logError("The MMHUB did not acknowledge a TLB flush.");
      return false;
    }
    for (const auto *reg : {&kMmSystemApertureLow, &kMmSystemApertureHigh, &kMmMxL1TlbCntl,
                            &kMmVmL2Cntl, &kMmVmContext0Cntl}) {
      dump(*reg);
    }
    return true;
  }

  const Firmware *findFirmware(const char *name) const {
    for (const auto &[named, firmware] : firmware_) {
      if (named == name) {
        return &firmware;
      }
    }
    return nullptr;
  }

  // The images amdgpu has the PSP load on this chip, in its order (the AMDGPU_UCODE_ID order), less
  // display firmware, which nothing here uses, and the video engine's if its file was not read.
  // Each compute file is two images, the engine's and its jump table's; the RLC file is four, its
  // three save/restore lists before the RLC's own. Empty, with `error` set, if a file is missing or
  // its header points outside it.
  std::vector<Image> firmwareImages(std::string &error) const {
    std::vector<Image> images;
    auto add = [&](std::string name, uint32_t type, std::span<const uint8_t> bytes) {
      if (bytes.empty()) {
        error = name + "'s header places it outside its file";
      }
      images.push_back({std::move(name), type, bytes});
    };

    const auto *sdma = findFirmware("sdma");
    const auto *ce = findFirmware("ce");
    const auto *pfp = findFirmware("pfp");
    const auto *me = findFirmware("me");
    const auto *mec = findFirmware("mec");
    const auto *mec2 = findFirmware("mec2");
    const auto *rlc = findFirmware("rlc");
    if (!rlc) {
      rlc = findFirmware("rlc_am4");
    }
    if (!sdma || !ce || !pfp || !me || !mec || !mec2 || !rlc) {
      error = "not every firmware file was read";
      return {};
    }

    add("SDMA0", kFwTypeSdma0, sdma->ucode());
    add("CE", kFwTypeCpCe, ce->ucode());
    add("PFP", kFwTypeCpPfp, pfp->ucode());
    add("ME", kFwTypeCpMe, me->ucode());

    // amdgpu_ucode_init_single_fw: the engine's image is the file's less its jump table, which is
    // loaded as an image of its own.
    for (const auto &[file, label, jumpType] : {std::tuple{mec, "MEC1", kFwTypeCpMecJumpTable1},
                                                std::tuple{mec2, "MEC2", kFwTypeCpMecJumpTable2}}) {
      auto tableOffset = size_t{file->word(kCpJumpTableOffset)} * 4;
      auto tableSize = size_t{file->word(kCpJumpTableSize)} * 4;
      add(label, kFwTypeCpMec,
          (tableSize <= file->ucodeSize())
              ? file->slice(file->ucodeOffset(), file->ucodeSize() - tableSize)
              : std::span<const uint8_t>());
      add(std::string(label) + " jump table", jumpType,
          file->slice(file->ucodeOffset() + tableOffset, tableSize));
    }

    // Header version 2.1 carries the save/restore lists; 2.0 has none to load.
    if ((rlc->headerMajor() == 2) && (rlc->headerMinor() >= 1)) {
      add("RLC restore list control", kFwTypeRlcRestoreListCntl,
          rlc->slice(rlc->word(kRlcListCntlOffset), rlc->word(kRlcListCntlSize)));
      add("RLC restore list GPM", kFwTypeRlcRestoreListGpm,
          rlc->slice(rlc->word(kRlcListGpmOffset), rlc->word(kRlcListGpmSize)));
      add("RLC restore list SRM", kFwTypeRlcRestoreListSrm,
          rlc->slice(rlc->word(kRlcListSrmOffset), rlc->word(kRlcListSrmSize)));
    }
    add("RLC", kFwTypeRlcG, rlc->ucode());
    if (const auto *vcn = findFirmware("vcn")) {
      add("VCN", kFwTypeVcn, vcn->ucode());
    }

    return error.empty() ? images : std::vector<Image>{};
  }

  // Copies each image into the staging area, page-aligned as amdgpu lays them out, and has the PSP
  // load it. Stops at the first the PSP does not accept, but for the video engine's, whose refusal
  // only leaves the GPU without it. Loading starts nothing: every engine stays halted until the
  // driver starts it. False if any other image was not loaded.
  bool loadFirmware(Psp &psp, uint64_t work) {
    std::string error;
    auto images = firmwareImages(error);
    if (images.empty()) {
      base::logError("Not loading firmware: %s.", error.c_str());
      return false;
    }

    uint64_t used = 0;
    for (const auto &image : images) {
      auto size = alignUp(image.bytes.size(), kPspPage);
      if (used + size > kStagingSize) {
        base::logError("The firmware does not fit the %llu KB staging area.",
                       static_cast<unsigned long long>(kStagingSize >> 10));
        return false;
      }

      auto staged = carveOut(work + kStagingOffset + used, image.bytes.size());
      memcpy(const_cast<uint8_t *>(staged.cpu), image.bytes.data(), image.bytes.size());
      used += size;

      base::logInfo("Loading %s (%zu bytes, type %u) through the PSP.", image.name.c_str(),
                    image.bytes.size(), image.type);
      base::logSync();
      auto result = psp.loadIpFirmware(image.type, staged);
      if (image.type == kFwTypeVcn) {
        vcnFirmware_ = 0;
        if (!result.completed || result.status || !result.firmwareAddress) {
          base::logError("The PSP did not load the video firmware (%s, status %x, at GPU %llx); "
                         "there will be no video engine.",
                         result.completed ? "completed" : "not completed", result.status,
                         static_cast<unsigned long long>(result.firmwareAddress));
          continue;
        }
        vcnFirmware_ = result.firmwareAddress;
        base::logInfo("The PSP put the video firmware at GPU %llx.",
                      static_cast<unsigned long long>(vcnFirmware_));
        continue;
      }
      if (!result.completed) {
        base::logError("The PSP did not complete loading %s; its status reads %x.",
                       image.name.c_str(), result.status);
        return false;
      }
      if (result.status) {
        base::logError("The PSP refused %s with status %x.", image.name.c_str(), result.status);
        return false;
      }
    }

    base::logInfo("The PSP loaded all %zu images.", images.size());
    return true;
  }

  // The first work for an engine: sets up the MMHUB's VMID 0 so SDMA reaches the carve-out, has
  // the SMU power SDMA up, starts its ring, and has it write one value and then fill a buffer,
  // polling memory for each. amdgpu's order, less interrupts and doorbells. Each step that can hang
  // is synced first, and a failure reports the engine's and hub's state. The hub and engine are
  // kept for the interrupt check. True if the fill was right.
  bool startSdma(uint64_t work) {
    if (!startMmhub(work)) {
      return false;
    }
    auto &hub = *hub_;

    base::logInfo("Powering SDMA up.");
    base::logSync();
    Smu smu(mmio_);
    auto power = smu.send(smu10::kPowerUpSdma);
    if (!power.ok()) {
      base::logError("The SMU answered PowerUpSdma with %s (%x).", Smu::describe(power.response),
                     power.response);
      return false;
    }

    auto ring = carveOut(work + kSdmaRingOffset, kPspPage);
    sdma_.emplace(mmio_, ring, carveOut(work + kSdmaWritebackOffset, kPspPage));
    auto &sdma = *sdma_;
    base::logInfo("Starting SDMA's ring at GPU %llx.", static_cast<unsigned long long>(ring.gpu));
    for (const auto *reg : {&kSdmaF32Cntl, &kSdmaStatus, &kSdmaCntl, &kSdmaRbCntl}) {
      dump(*reg);
    }
    base::logSync();
    sdma.start(&variant() == &kRaven2);

    base::logInfo("SDMA started. Writing one value through it.");
    base::logSync();
    if (!sdma.testRing()) {
      base::logError("SDMA did not write the value.");
      reportSdma(sdma, hub);
      return false;
    }

    auto target = carveOut(work + kFillOffset, kFillSize);
    auto *before = target.cpu - 4;
    auto *after = target.cpu + kFillSize;
    write32(before, kFillGuard);
    write32(after, kFillGuard);
    memset(const_cast<uint8_t *>(target.cpu), 0, kFillSize);
    publish();

    base::logInfo("SDMA wrote the value. Filling %zu KB at GPU %llx with %08x.", kFillSize >> 10,
                  static_cast<unsigned long long>(target.gpu), kFillPattern);
    base::logSync();
    if (!sdma.fill(target, kFillPattern)) {
      base::logError("SDMA did not write the fill's fence.");
      reportSdma(sdma, hub);
      return false;
    }

    size_t wrong = 0;
    size_t first = kFillSize;
    for (size_t offset = 0; offset < kFillSize; offset += 4) {
      if (read32(target.cpu + offset) != kFillPattern) {
        first = std::min(first, offset);
        ++wrong;
      }
    }
    auto guards = (read32(before) == kFillGuard) && (read32(after) == kFillGuard);
    if (wrong || !guards) {
      base::logError("SDMA's fill is wrong: %zu of %zu dwords differ, the first at %zx (%08x); the "
                     "guards %s.",
                     wrong, kFillSize / 4, first,
                     (first < kFillSize) ? read32(target.cpu + first) : 0,
                     guards ? "are intact" : "were overwritten");
      return false;
    }

    base::logInfo("SDMA filled %zu KB and wrote its fence.", kFillSize >> 10);
    return true;
  }

  // Nothing uses SDMA once its traps have arrived, so it is stopped and powered down as
  // sdma_v4_0_hw_fini leaves it before a suspend. amdgpu keeps it running instead, for its own
  // copies and page table updates, and lets it power itself down while idle.
  void powerDownSdma() {
    base::logInfo("Stopping SDMA, which nothing uses after its checks, and powering it down.");
    base::logSync();
    if (!sdma_->stop()) {
      base::logWarning("SDMA did not go idle (SDMA0_STATUS_REG %08x); leaving it running.",
                       read(kSdmaStatus));
      return;
    }
    sdma_.reset();
    sdmaPoweredDown_ = true;
    if (sendPowerDownSdma()) {
      base::logInfo("SDMA is halted and powered down.");
    }
  }

  // True if the SMU answered OK. `when`, if given, says in a warning when it was sent: "after
  // waking", say.
  bool sendPowerDownSdma(const char *when = nullptr) {
    auto answer = Smu(mmio_).send(smu10::kPowerDownSdma);
    if (!answer.ok()) {
      base::logWarning("The SMU answered PowerDownSdma%s%s with %s (%x).", when ? " " : "",
                       when ? when : "", Smu::describe(answer.response), answer.response);
    }
    return answer.ok();
  }

  // Gives the function a message interrupt, programs its first MSI-X vector with it, and starts the
  // IH's ring, then starts the pump and the check. The vector is in the register BAR, already
  // mapped. False, with `reason` set, if there is no interrupt to take.
  base::Async<bool> startInterrupts(uint64_t work, const char *&reason) {
    try {
      interrupt_ = base::InterruptRef::createMessage(access_, messageAddress_, messageData_);
    } catch (const std::exception &) {
      reason = "the function could not be given a message interrupt";
      co_return false;
    }

    pci_.probe(configuration_);
    volatile uint8_t *bars[6] = {};
    bars[kRegisterBar] = registers_;
    if (pci_.neededRegisters() & ~(1u << kRegisterBar)) {
      reason = "its MSI-X table is not in the register BAR";
      co_return false;
    }
    if (!pci_.programOneVector(bars, messageAddress_, messageData_, reason)) {
      co_return false;
    }

    auto ring = carveOut(work + kIhRingOffset, kIhRingSize);
    base::logInfo("Programmed %s. Starting the IH's ring at GPU %llx.",
                  pci_.usesMsix() ? "MSI-X" : "MSI", static_cast<unsigned long long>(ring.gpu));
    base::logSync();
    ih_.emplace(mmio_, ring, carveOut(work + kIhWritebackOffset, kPspPage));
    ih_->start(carveOut(work + kDefaultPageOffset, kPspPage));
    for (const auto *reg : {&kIhRbCntl, &kIhRbBase, &kIhRbWptr, &kIhRbRptr, &kIhStatus}) {
      dump(*reg);
    }

    work_ = work;
    executor_.spawn(pump());
    executor_.spawn(checkInterrupts());
    co_return true;
  }

  // Takes every IH entry after each interrupt. SDMA traps and the graphics ring's and compute
  // queue's end-of-pipe interrupts are counted for the checks; anything else is logged, up to
  // kLoggedEntries entries in all, since nothing else is expected yet.
  base::Task pump() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, interrupt_.handle());
      if (status != SystemCallError::kSuccess) {
        base::logWarning("Waiting for %s's interrupt failed with %ld.", name_.c_str(),
                         static_cast<long>(status));
        co_return;
      }

      ++interrupts_;

      // The kernel object before the ring. Acknowledging discards every arrival counted so far, and
      // writing the read pointer below re-arms the vector, which sends a message at once if
      // entries were written after the drain. Acknowledged after that write, the message would be
      // discarded and the entries would wait for an unrelated interrupt.
      interrupt_.acknowledge();

      bool retired = false;
      InterruptRing::Entry entry;
      while (ih_->take(entry)) {
        ++entries_;
        Counted *counted = nullptr;
        if ((entry.client == kClientSdma0) && (entry.source == kSourceSdmaTrap)) {
          counted = &sdmaTraps_;
        } else if ((entry.client == kClientGrbmCp) && (entry.source == kSourceCpEndOfPipe)) {
          if (entry.ring == 0) {
            counted = &endOfPipes_;
            if (gfxSubmitter_) {
              gfxSubmitter_->retire();
              retired = true;
            }
          } else if (compute_ && (entry.ring == compute_->ringId())) {
            counted = &computeEndOfPipes_;
            if (computeSubmitter_) {
              computeSubmitter_->retire();
              retired = true;
            }
          } else if (translated_ && (entry.ring == translated_->ringId())) {
            counted = &translatedEndOfPipes_;
          }
        } else if ((entry.client == kClientGrbmCp) &&
                   ((entry.source == kSourceCpBadOpcode) || (entry.source == kSourceCpPrivReg) ||
                    (entry.source == kSourceCpPrivInstr))) {
          // The ring stops on the packet it rejected, so whatever is queued there never completes.
          auto timeline = (entry.ring == 0)                                  ? kGraphicsTimeline
                          : (compute_ && (entry.ring == compute_->ringId())) ? kComputeTimeline
                                                                             : 0u;
          base::logError("The CP rejected a packet on ring %u (source %u).", entry.ring,
                         entry.source);
          if (server_ && timeline) {
            auto *ring = (timeline == kGraphicsTimeline)
                             ? (gfxSubmitter_ ? &*gfxSubmitter_ : nullptr)
                             : (computeSubmitter_ ? &*computeSubmitter_ : nullptr);
            const Context *culprit = ring ? ring->oldest() : nullptr;
            char why[80];
            snprintf(why, sizeof(why), "the CP rejected a packet on ring %u (source %u)",
                     entry.ring, entry.source);
            requestReset(why, culprit);
            server_->ringFailed(timeline);
          }
          counted = &rejected_;
        } else if (entry.client == Vcn::kClient) {
          // vcn_v1_0_process_interrupt: the decode ring's system message, or an encode ring's.
          std::optional<unsigned> ring;
          if (entry.source == Vcn::kSourceDecode) {
            ring = 0;
          } else if ((entry.source >= Vcn::kSourceEncode) &&
                     (entry.source < Vcn::kSourceEncode + Vcn::kEncodeRings)) {
            ring = 1 + entry.source - Vcn::kSourceEncode;
          }
          if (ring) {
            counted = &vcnTraps_[*ring];
            videoLastUse_ = std::chrono::steady_clock::now();
            if (videoSubmitters_[*ring]) {
              videoSubmitters_[*ring]->retire();
              retired = true;
            }
          }
        } else if ((entry.client == kClientDce) && (entry.source == kSourceHpd)) {
          // Acknowledged here, as amdgpu's handler does, and read in a task of its own, since
          // reading what is connected takes milliseconds the other entries should not wait. A
          // DisplayPort sink's short pulse comes with the pin past kHpdRxContext.
          counted = &hotPlugs_;
          auto context = entry.data[0];
          if (connectors_ && (context < kHpdPins)) {
            connectors_->acknowledge(context);
            executor_.spawn(hotPlug(context));
          } else if (connectors_ && (context >= kHpdRxContext) &&
                     (context < kHpdRxContext + kHpdPins)) {
            connectors_->acknowledgeShortPulse(context - kHpdRxContext);
            executor_.spawn(shortPulse(context - kHpdRxContext));
          }
        } else if ((entry.client == kClientDce) && (entry.source >= kSourceHubp0Flip) &&
                   (entry.source <= kSourceHubp0Flip + 1)) {
          // Acknowledged at the pipe as amdgpu's display core does, or it would stay raised.
          counted = &flips_;
          unsigned pipe = entry.source - kSourceHubp0Flip;
          mmio_.modify(at(kHubp0FlipInterrupt, pipe, kHubpStride), 0, kFlipInterruptClear);
          if (auto *presenter =
                  pipe ? (lighting_ ? &lighting_->pipePresenter() : nullptr) : presenter_.get()) {
            presenter->flipped();
          }
        } else if (((entry.client == kClientUtcl2) || (entry.client == kClientVmc)) &&
                   (entry.source == kSourceVmFault)) {
          // gmc_v9_0_process_interrupt's decoding.
          counted = &faults_;
          lastFault_.client = entry.client;
          lastFault_.vmid = entry.vmid;
          lastFault_.address =
              (uint64_t{entry.data[0]} << 12) | (uint64_t{entry.data[1] & 0xf} << 44);
          lastFault_.retry = entry.data[1] & 0x80;
          lastFault_.write = entry.data[1] & 0x20;
          // A client's context faults on the GFXHUB through the graphics and compute engines, and
          // on the MMHUB through the video engine.
          auto &hub = (entry.client == kClientUtcl2) ? *gfxHub_ : *hub_;
          if (server_) {
            auto status = hub.lastFault().status;
            hub.clearFault();
            if (entry.vmid) {
              server_->fault(entry.vmid, lastFault_.address, status,
                             (entry.client == kClientUtcl2) ? kGfxhubNumber : kMmhubNumber);
            }
          }
        }
        if (counted) {
          ++counted->count;
          counted->last = std::chrono::steady_clock::now();
        }
        if (!counted && (logged_ < kLoggedEntries)) {
          ++logged_;
          base::logInfo("IH entry: client %u, source %u, ring %u, VMID %u, PASID %u, data %08x "
                        "%08x %08x %08x.",
                        entry.client, entry.source, entry.ring, entry.vmid, entry.pasid,
                        entry.data[0], entry.data[1], entry.data[2], entry.data[3]);
        }
      }
      if (ih_->overflowed()) {
        base::logWarning("The IH's ring overflowed; entries were lost.");
      }

      // Re-arms the vector; see the acknowledgement above.
      ih_->release();
      if (retired && server_) {
        server_->retired();
      }
    }
  }

  // How many of one kind of IH entry the pump has taken, and when it took the last.
  struct Counted {
    uint64_t count = 0;
    std::chrono::steady_clock::time_point last;
  };

  // Has an engine write kInterruptRounds fences, each followed by an interrupt, waiting for each
  // interrupt's entry before the next, and reports how long each took from submission to the pump
  // taking it. On a timeout, reports whether the fence was written, the IH's state and `report`'s.
  base::Async<bool> checkRounds(const char *engine, const char *interrupt, Counted &counted,
                                std::function<uint32_t()> submit,
                                std::function<bool(uint32_t)> signalled,
                                std::function<void()> report) {
    auto timer = base::Timer::create();
    for (unsigned round = 1; round <= kInterruptRounds; ++round) {
      auto before = counted.count;
      base::logInfo("Having %s raise %s %u of %u.", engine, interrupt, round, kInterruptRounds);
      base::logSync();
      auto submitted = std::chrono::steady_clock::now();
      auto value = submit();

      auto deadline = submitted + kInterruptTimeout;
      while ((counted.count == before) && (std::chrono::steady_clock::now() < deadline)) {
        timer.setAfter(std::chrono::microseconds(kInterruptPollMicroseconds));
        (void)co_await base::Awaitable(executor_, timer.handle());
      }

      if (counted.count == before) {
        base::logError("No %s arrived from %s: the fence %s written; %llu interrupts and %llu "
                       "entries so far.",
                       interrupt, engine, signalled(value) ? "was" : "was not",
                       static_cast<unsigned long long>(interrupts_),
                       static_cast<unsigned long long>(entries_));
        base::logError("  IH write pointer %x written back, %08x in its register; read pointer %x",
                       ih_->writtenBackWritePointer(), read(kIhRbWptr), ih_->readPointer());
        for (const auto *reg : {&kIhRbCntl, &kIhRbRptr, &kIhStatus}) {
          dump(*reg);
        }
        report();
        co_return false;
      }

      auto micros =
          std::chrono::duration_cast<std::chrono::microseconds>(counted.last - submitted).count();
      base::logInfo("%s %u from %s arrived %lld us after submission; the fence %s written.",
                    interrupt, round, engine, static_cast<long long>(micros),
                    signalled(value) ? "was" : "was not");
    }

    base::logInfo("Every %s from %s arrived through the IH and MSI-X, %u in all; %llu interrupts, "
                  "%llu entries so far.",
                  interrupt, engine, kInterruptRounds, static_cast<unsigned long long>(interrupts_),
                  static_cast<unsigned long long>(entries_));
    co_return true;
  }

  // SDMA's traps first, since they need only what is already running; then the graphics engines,
  // started now, and their end-of-pipe interrupts.
  base::Task checkInterrupts() {
    Refusing refusing{callers_.gate()};
    auto &sdma = *sdma_;
    sdma.enableTrap();
    auto sdmaWorks = co_await checkRounds(
        "SDMA", "trap", sdmaTraps_, [&sdma] { return sdma.signal(); },
        [&sdma](uint32_t value) { return sdma.signalled(value); },
        [this] {
          for (const auto *reg : {&kSdmaCntl, &kSdmaStatus}) {
            dump(*reg);
          }
        });
    if (!sdmaWorks) {
      co_return;
    }
    powerDownSdma();
    (void)co_await checkFlip();
    if (!startGraphics()) {
      co_return;
    }

    auto &gfx = *gfx_;
    gfx.enableInterrupts();
    auto gfxWorks = co_await checkRounds(
        "the CP", "end-of-pipe interrupt", endOfPipes_, [&gfx] { return gfx.signal(); },
        [&gfx](uint32_t value) { return gfx.signalled(value); },
        [this, &gfx] { reportGraphics(gfx); });
    if (!gfxWorks || !(co_await startCompute())) {
      co_return;
    }

    // The doorbell first, as amdgpu uses it. If no interrupt comes, the queue has not run, which
    // hangs nothing, so the MECs are then told to poll the write pointer and the check repeats.
    auto &compute = *compute_;
    compute.enableInterrupts();
    auto submit = [&compute] { return compute.signal(); };
    auto signalled = [&compute](uint32_t value) { return compute.signalled(value); };
    auto report = [this, &compute] { reportCompute(compute); };
    if (!(co_await checkRounds("the compute queue", "end-of-pipe interrupt", computeEndOfPipes_,
                               submit, signalled, report))) {
      base::logWarning("Turning on write pointer polling for the compute queue.");
      compute.enablePolling();
      computePolling_ = true;
      if (!(co_await checkRounds("the polled compute queue", "end-of-pipe interrupt",
                                 computeEndOfPipes_, submit, signalled, report))) {
        co_return;
      }
    }

    refusing.armed = false;
    executor_.spawn(checkTranslation());
  }

  // A second compute queue in VMID 1, whose ring, writeback page and end-of-pipe buffer the CP
  // reaches only through page tables this driver writes: three fences through translation, one to
  // each page of system memory, then the kernel rings running the context's indirect buffers. If
  // those pass, the driver serves clients; or, with amdgpufault=1 on the boot command line, first
  // has the queue write to an unmapped page, which should fault and leave the first MEC stopped,
  // and resets the GPU, serving clients only if that brings it back.
  base::Task checkTranslation() {
    Refusing refusing{callers_.gate()};
    if (!(co_await startInterfaceQueue()) || !startTranslated()) {
      co_return;
    }

    auto &queue = *translated_;
    queue.enableInterrupts();
    auto submit = [&queue] { return queue.signal(); };
    auto signalled = [&queue](uint32_t value) { return queue.signalled(value); };
    auto report = [this, &queue] { reportCompute(queue); };
    if (!(co_await checkRounds("the VMID 1 queue", "end-of-pipe interrupt", translatedEndOfPipes_,
                               submit, signalled, report))) {
      co_return;
    }

    // A fence into each page of kSystemPages through the context's page tables, read when its
    // interrupt arrives, and again after the queue writes an ordinary fence, whose RELEASE_MEM
    // writes the GPU's L2 back before writing its own value. The pages are snooped, so the
    // processor's cache needs no maintenance.
    for (size_t index = 0; index < std::size(kSystemPages); ++index) {
      const auto &kind = kSystemPages[index];
      auto offset = index * kPspPage;
      auto *page = systemBuffer_->cpu() + offset;
      auto address = kProcessBase + kProcessSystemOffset + offset;

      auto endsBefore = translatedEndOfPipes_.count;
      base::logInfo("Having the VMID 1 queue write a fence to %s system memory at GPU %llx.",
                    kind.name, static_cast<unsigned long long>(address));
      base::logSync();
      auto submitted = std::chrono::steady_clock::now();
      auto value = queue.signalAt(address);
      auto arrived = co_await waitForMore(translatedEndOfPipes_, endsBefore);
      auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                         translatedEndOfPipes_.last - submitted)
                         .count();
      auto atInterrupt = read32(page);

      auto writebackBefore = translatedEndOfPipes_.count;
      auto writebackValue = queue.signal();
      auto wroteBack = (co_await waitForMore(translatedEndOfPipes_, writebackBefore)) &&
                       queue.signalled(writebackValue);
      auto afterWriteback = read32(page);

      auto expected = arrived && wroteBack && (afterWriteback == value) &&
                      ((atInterrupt == value) == kind.immediate);
      if (expected) {
        base::logInfo("  Its interrupt arrived %lld us after submission; the fence was in memory "
                      "%s.",
                      static_cast<long long>(elapsed),
                      kind.immediate ? "then" : "after the next fence's L2 writeback");
      } else {
        base::logError("  Fence %x to %s memory: interrupt %s, read %x; the next fence %s, then "
                       "read %x. Physical %llx, PTE %016llx.",
                       value, kind.name, arrived ? "arrived" : "missing", atInterrupt,
                       wroteBack ? "was written" : "was not written", afterWriteback,
                       static_cast<unsigned long long>(systemBuffer_->physical(offset)),
                       static_cast<unsigned long long>(context_->entry(address)));
      }
    }
    for (const auto *reg : {&kGcCpcUtcl1Status, &kGcCpcUtcl1Error}) {
      dump(*reg);
    }
    auto systemFault = gfxHub_->lastFault();
    base::logInfo("  GFXHUB fault status %08x at GPU %llx after the system memory fences.",
                  systemFault.status, static_cast<unsigned long long>(systemFault.address));

    if (!(co_await checkSubmissions())) {
      base::logError("Not serving clients, since a kernel ring may be stopped.");
      co_return;
    }
    (void)co_await checkVideo();
    if (base::commandLineOption(kFaultCheckOption) != "1") {
      refusing.armed = !serve();
      co_return;
    }

    // The CPC does not retry: whatever VMID 1 allows, its write to an unmapped page raises a
    // no-retry fault and stalls the first MEC's firmware on the packet. Neither a dequeue request,
    // a pipe reset, nor the kernel interface queue's RESET_QUEUES removes the queue, and the
    // pipe's other queue stops too, so the MEC does no more work until the GPU is reset.
    auto unmapped = kProcessBase + kUnmappedOffset;
    auto faultsBefore = faults_.count;
    base::logInfo("Having the VMID 1 queue write a fence to unmapped GPU address %llx; the first "
                  "MEC will stop.",
                  static_cast<unsigned long long>(unmapped));
    base::logSync();
    queue.signalAt(unmapped);
    co_await waitForMore(faults_, faultsBefore);

    auto registers = gfxHub_->lastFault();
    if (faults_.count == faultsBefore) {
      base::logError("No fault arrived for the unmapped write; the GFXHUB's fault status reads "
                     "%08x at GPU %llx.",
                     registers.status, static_cast<unsigned long long>(registers.address));
      reportCompute(queue);
      co_return;
    }
    base::logInfo("The write faulted: IH client %x, VMID %u, GPU %llx (%s, %s), %llu fault "
                  "entries; the GFXHUB's fault status reads %08x at GPU %llx.",
                  lastFault_.client, lastFault_.vmid,
                  static_cast<unsigned long long>(lastFault_.address),
                  lastFault_.write ? "write" : "read", lastFault_.retry ? "retry" : "no retry",
                  static_cast<unsigned long long>(faults_.count - faultsBefore), registers.status,
                  static_cast<unsigned long long>(registers.address));
    for (const auto *reg : {&kGcCpcUtcl1Status, &kGcCpcUtcl1Error}) {
      dump(*reg);
    }
    gfxHub_->clearFault();

    // The first compute queue shares the stopped MEC's pipe, so a fence on it shows whether the
    // reset brought the MEC back before clients are served.
    if (!(co_await reset("the check's write to an unmapped page stopped the first MEC (" +
                             std::string(kFaultCheckOption) + "=1)",
                         std::nullopt))) {
      co_return;
    }
    // Whether the reset left the faulted queue active, for the MEC to go back to: nothing starts
    // it again.
    base::logInfo("The faulted VMID 1 queue after the reset:");
    reportComputeState(queue, false);
    auto &compute = *compute_;
    if (!(co_await checkRounds(
            "the compute queue after the reset", "end-of-pipe interrupt", computeEndOfPipes_,
            [&compute] { return compute.signal(); },
            [&compute](uint32_t value) { return compute.signalled(value); },
            [this, &compute] { reportCompute(compute); }))) {
      co_return;
    }
    refusing.armed = !serve();
  }

  // The kernel rings running the context's indirect buffers, as a client's submissions will run:
  // each round's buffer is a WRITE_DATA of a value to the context's target address, run by the
  // graphics ring or the VMID 0 compute queue in VMID 1, and the round passes once the context's
  // progress page reports it and the value is in the page the address maps to now and not the
  // other. False, after a report, if a round does not.
  base::Async<bool> checkSubmissions() {
    for (const auto &minimum : kWriteWaitFirmware) {
      const auto *file = findFirmware(minimum.name);
      auto feature = file ? file->word(kCpFeatureVersion) : 0;
      if (!file || (file->version() < minimum.version) || (feature < kWriteWaitFeature)) {
        base::logError("Not checking submissions: the %s firmware (%x, feature %u) cannot flush a "
                       "VMID from a ring.",
                       minimum.name, file ? file->version() : 0, feature);
        co_return false;
      }
    }

    auto &context = *context_;
    using Heap = Buffer::Heap;
    auto *indirect = context.allocate(Heap::kVram, kPspPage);
    Buffer *pages[] = {context.allocate(Heap::kVram, kPspPage),
                       context.allocate(Heap::kVram, kPspPage)};
    auto indirectAddress = kProcessBase + kProcessIndirectOffset;
    auto target = kProcessBase + kProcessTargetOffset;
    if (!indirect || !pages[0] || !pages[1] ||
        !context.map(indirectAddress, *indirect, 0, kPspPage)) {
      base::logError("Not checking submissions: the context's buffers were not there.");
      co_return false;
    }
    gfxSubmitter_.emplace(*gfx_, *gfxHub_, kGfxInvalidationEngine);
    computeSubmitter_.emplace(*compute_, *gfxHub_, kComputeInvalidationEngine);

    uint32_t expected[2] = {0, 0};
    std::optional<unsigned> mappedPage;
    bool allPassed = true;
    for (size_t index = 0; index < std::size(kSubmissionRounds); ++index) {
      const auto &round = kSubmissionRounds[index];
      if (mappedPage != round.page) {
        if (mappedPage) {
          context.unmap(target, kPspPage);
        }
        if (!context.map(target, *pages[round.page], 0, kPspPage)) {
          base::logError("Could not map the target address for submission round %zu.", index + 1);
          co_return false;
        }
        mappedPage = round.page;
      }

      auto *name = round.graphics ? "the graphics ring" : "the compute queue";
      auto &submitter = round.graphics ? *gfxSubmitter_ : *computeSubmitter_;
      auto &counted = round.graphics ? endOfPipes_ : computeEndOfPipes_;
      auto timeline = round.graphics ? kGfxTimeline : kComputeTimeline;
      // Writes an indirect buffer in slot `slot` that stores `value` at the target, submits it,
      // waits for it and reads both pages. Not completed if it was refused or never reported.
      struct Outcome {
        bool completed = false;
        bool flushed = false;
        uint32_t found[2] = {0, 0};
        long long micros = 0;
      };
      auto run = [&](size_t slot, uint32_t value) -> base::Async<Outcome> {
        auto offset = slot * kIndirectStride;
        auto *at = indirect->cpu() + offset;
        uint32_t dwords = 0;
        pm4::writeData([&](uint32_t dword) { write32(at + 4 * dwords++, dword); }, target, value);
        publish();

        Outcome outcome;
        auto before = counted.count;
        base::logSync();
        auto submitted = std::chrono::steady_clock::now();
        IndirectBuffer buffer{indirectAddress + offset, dwords};
        auto result = submitter.submit(context, timeline, {&buffer, 1});
        if (result.refused != Submitter::Refused::kNone) {
          base::logError("  The submission was refused: %s.", Submitter::describe(result.refused));
          co_return outcome;
        }
        auto arrived = co_await waitForMore(counted, before);
        auto reported = context.progress().completed[timeline];
        outcome.completed = arrived && (reported == result.sequence);
        outcome.flushed = result.flushed;
        outcome.found[0] = read32(pages[0]->cpu());
        outcome.found[1] = read32(pages[1]->cpu());
        outcome.micros =
            std::chrono::duration_cast<std::chrono::microseconds>(counted.last - submitted).count();
        if (!outcome.completed) {
          base::logError("  Sequence %u on timeline %u: interrupt %s, progress page reports %u.",
                         result.sequence, timeline, arrived ? "arrived" : "missing", reported);
        }
        co_return outcome;
      };

      auto value = 0x5b000000u | static_cast<uint32_t>(index + 1);
      base::logInfo("Submission %zu: %s runs an indirect buffer in VMID %u writing %x to GPU %llx, "
                    "mapped to page %u.",
                    index + 1, name, context.vmid(), value, static_cast<unsigned long long>(target),
                    round.page);
      auto outcome = co_await run(index, value);
      expected[round.page] = value;
      if (!outcome.completed) {
        if (round.graphics) {
          reportGraphics(*gfx_);
        } else {
          reportCompute(*compute_);
        }
        co_return false;
      }

      auto landed = (outcome.found[0] == expected[0]) && (outcome.found[1] == expected[1]);
      if (landed && (outcome.flushed == round.flush)) {
        base::logInfo("  Completed %lld us after submission, %s a VM flush; the pages read %x and "
                      "%x.",
                      outcome.micros, outcome.flushed ? "with" : "without", outcome.found[0],
                      outcome.found[1]);
        continue;
      }
      allPassed = false;
      base::logError("  Completed %s a VM flush (expected %s); the pages read %x and %x, expected "
                     "%x and %x.",
                     outcome.flushed ? "with" : "without", round.flush ? "with" : "without",
                     outcome.found[0], outcome.found[1], expected[0], expected[1]);
      if (!landed) {
        base::logError("  Target PTE %016llx; page 0 at physical %llx, page 1 at %llx.",
                       static_cast<unsigned long long>(context.entry(target)),
                       static_cast<unsigned long long>(pages[0]->physical(0)),
                       static_cast<unsigned long long>(pages[1]->physical(0)));
        memcpy(expected, outcome.found, sizeof(expected));
      }
    }

    if (!allPassed) {
      co_return false;
    }
    base::logInfo("The kernel rings ran %zu indirect buffers in VMID %u and reported each on the "
                  "context's progress page.",
                  std::size(kSubmissionRounds), context.vmid());
    co_return true;
  }

  // The video engine's memory in the work area, with its firmware where the PSP last put it.
  Vcn::Memory videoMemory() const {
    const auto *file = findFirmware("vcn");
    auto ring = [this](uint64_t offset) { return carveOut(work_ + offset, Vcn::kRingSize); };
    return Vcn::Memory{
        // vcn_v1_0_mc_resume_spg_mode's window over the firmware: the file's size and four bytes.
        .firmware = vcnFirmware_,
        .firmwareSize =
            static_cast<uint32_t>(alignUp(file ? file->bytes().size() + 4 : 0, kPspPage)),
        .stack = carveOut(work_ + kVcnStackOffset, Vcn::kStackSize),
        .context = carveOut(work_ + kVcnContextOffset, Vcn::kContextSize),
        .decodeRing = ring(kVcnDecodeRingOffset),
        .encodeRings = {ring(kVcnEncodeRingOffset), ring(kVcnEncodeRingOffset + Vcn::kRingSize)},
        .jpegRing = ring(kVcnJpegRingOffset),
        .fences = carveOut(work_ + kVcnFenceOffset, kPspPage),
    };
  }

  // Powers the video engine up and starts it, with its stack and context as the firmware left them
  // when it last stopped, as amdgpu keeps them across power gating and restores them after a
  // suspend; only the first start has them cleared (see checkVideo). False, with the engine powered
  // down again, if the SMU refuses or the VCPU never reports idle.
  bool startVideo() {
    vcn_->setFirmware(vcnFirmware_);

    Smu smu(mmio_);
    auto power = smu.send(smu10::kPowerUpVcn, 0);
    if (!power.ok()) {
      base::logError("The SMU answered PowerUpVcn with %s (%x).", Smu::describe(power.response),
                     power.response);
      return false;
    }
    if (!vcn_->start()) {
      base::logError("The video engine's VCPU did not report idle after ten resets.");
      reportVideo();
      (void)vcn_->stop();
      (void)smu.send(smu10::kPowerDownVcn, 0);
      return false;
    }
    return true;
  }

  // Stops the video engine and powers it down, as vcn_v1_0_idle_work_handler does once its rings
  // are idle. Its clocks' ceiling is lowered first and put back after, which amdgpu does not do:
  // without it, the SMU can go on holding the data fabric at its fastest with the engine off.
  void stopVideo() {
    Smu smu(mmio_);
    auto limitClocks = [&smu](uint32_t clocks) {
      auto answer = smu.send(smu10::kSetSoftMaxVcn, clocks);
      if (!answer.ok()) {
        base::logWarning("The SMU answered SetSoftMaxVcn with %s (%x).",
                         Smu::describe(answer.response), answer.response);
      }
    };

    limitClocks(smu10::kVcnClocksLowest);
    if (!vcn_->stop()) {
      base::logWarning("The video engine did not drain or power its tiles down in time.");
      reportVideo();
    }
    auto power = smu.send(smu10::kPowerDownVcn, 0);
    if (!power.ok()) {
      base::logWarning("The SMU answered PowerDownVcn with %s (%x).", Smu::describe(power.response),
                       power.response);
    }
    limitClocks(smu10::kVcnClocksAutomatic);
  }

  // Powers the video engine up for a submission to one of its rings, if it is not already, as
  // vcn_v1_0_ring_begin_use does: GFXOFF held off while it runs, as amdgpu does on Raven, then the
  // engine powered up and started, and a task that powers it down once idle. Each ring flushes a
  // VMID again before its next use of it, since the engine's own translation cache did not keep
  // its contents. False if it could not be started.
  bool wakeVideo() {
    videoLastUse_ = std::chrono::steady_clock::now();
    if (videoPowered_) {
      return true;
    }
    if (!vcn_ || !vcnFirmware_) {
      return false;
    }
    if (gfxOff_) {
      gfxOff_->hold();
      videoHoldsGfx_ = true;
    }
    auto started = std::chrono::steady_clock::now();
    if (!startVideo()) {
      if (videoHoldsGfx_) {
        gfxOff_->release();
        videoHoldsGfx_ = false;
      }
      return false;
    }
    videoPowered_ = true;
    ++videoWakes_;
    auto took = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started)
                    .count();
    // The first is logged: checkVideoContext's at bring-up, and a client's after it (see
    // checkVideo).
    if (videoWakes_ == 1) {
      base::logInfo("The video engine powered up in %lld us.", static_cast<long long>(took));
    } else {
      base::logDebug("The video engine powered up for a client in %lld us (%llu times so far).",
                     static_cast<long long>(took), static_cast<unsigned long long>(videoWakes_));
    }
    for (auto &submitter : videoSubmitters_) {
      if (submitter) {
        (void)submitter->restarted();
      }
    }
    if (!watchingVideo_) {
      watchingVideo_ = true;
      executor_.spawn(watchVideo());
    }
    return true;
  }

  // Stops the video engine and powers it down, if it is powered, and lets GFXOFF go.
  void sleepVideo() {
    if (!videoPowered_) {
      return;
    }
    videoPowered_ = false;
    stopVideo();
    if (videoHoldsGfx_) {
      gfxOff_->release();
      videoHoldsGfx_ = false;
    }
  }

  // Gpu.powerReport's text. The power status registers are outside the engines they describe, so
  // reading them wakes neither, and the SMU answers whether they are on or off.
  // The graphics engine's recent activity in percent, as the SMU reports it, on firmware that
  // answers.
  std::optional<uint32_t> graphicsBusy() const {
    const auto &chip = variant();
    if (&chip == &kRaven2) {
      return std::nullopt;
    }
    auto minimum =
        (chip.device == 0x15d8) ? smu10::kGfxBusyVersionPicasso : smu10::kGfxBusyVersionRaven;
    if (smuVersion_ < minimum) {
      return std::nullopt;
    }
    auto answer = Smu(mmio_).send(smu10::kGetGfxBusy);
    if (!answer.ok()) {
      return std::nullopt;
    }
    return std::min(answer.value, uint32_t{100});
  }

  // Gpu.powerSample's answer: the clocks and load now, and each ring's accounting.
  void powerSample(::Gpu::PowerSampleResults::Builder results) {
    Smu smu(mmio_);
    auto graphics = smu.send(smu10::kGetGfxclkFrequency);
    auto fabric = smu.send(smu10::kGetFclkFrequency);
    auto busy = graphicsBusy();
    results.setGraphicsClock(graphics.ok() ? graphics.value : 0);
    results.setFabricClock(fabric.ok() ? fabric.value : 0);
    results.setBusy(busy ? static_cast<int8_t>(*busy) : int8_t{-1});
    results.setGraphicsOn(gfxOff_ ? gfxOff_->state().engineOn : true);

    auto all = rings();
    auto list = results.initRings(static_cast<unsigned>(all.size()));
    for (unsigned at = 0; at < list.size(); ++at) {
      const auto &[name, ring] = all[at];
      auto into = list[at];
      into.setName(name);
      into.setPending(static_cast<uint32_t>(ring->pending()));
      if (auto now = ring->idleNow()) {
        into.setIdleNow(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(now->since).count()));
        into.setIdleAfter(now->after->c_str());
      }

      size_t pairs = 0;
      for (const auto &[before, afters] : ring->idle()) {
        pairs += afters.size();
      }
      auto idle = into.initIdle(static_cast<unsigned>(pairs));
      unsigned index = 0;
      for (const auto &[before, afters] : ring->idle()) {
        for (const auto &[after, times] : afters) {
          auto entry = idle[index++];
          entry.setBefore(before.c_str());
          entry.setAfter(after.c_str());
          entry.setCount(times.count);
          entry.setMicroseconds(times.microseconds);
          auto lengths = entry.initLengths(static_cast<unsigned>(times.lengths.size()));
          for (unsigned bucket = 0; bucket < lengths.size(); ++bucket) {
            lengths.set(bucket, times.lengths[bucket]);
          }
        }
      }

      auto work = into.initWork(static_cast<unsigned>(ring->work().size()));
      index = 0;
      for (const auto &[application, times] : ring->work()) {
        auto entry = work[index++];
        entry.setApplication(application.c_str());
        entry.setSubmissions(times.submissions);
        entry.setMicroseconds(times.microseconds);
      }
    }
  }

  std::string powerReport() const {
    std::string report;
    auto status = mmio_.read(kPwrMiscCntlStatus);
    size_t graphics = gfxSubmitter_ ? gfxSubmitter_->pending() : 0;
    size_t compute = computeSubmitter_ ? computeSubmitter_->pending() : 0;
    if (gfxOff_) {
      auto state = gfxOff_->state();
      appendLine(report,
                 "Graphics: %s; GFXOFF %s, %u hold(s); %zu submission(s) pending, %zu on compute; "
                 "PWR_MISC_CNTL_STATUS %08x",
                 state.engineOn ? "on" : "off", state.allowed ? "allowed" : "disallowed",
                 state.holds, graphics, compute, status);
    } else {
      appendLine(report,
                 "Graphics: on, GFXOFF not in use; %zu submission(s) pending, %zu on compute; "
                 "PWR_MISC_CNTL_STATUS %08x",
                 graphics, compute, status);
    }

    if (vcn_) {
      size_t video[kVideoRings] = {};
      for (unsigned index = 0; index < kVideoRings; ++index) {
        video[index] = videoSubmitters_[index] ? videoSubmitters_[index]->pending() : 0;
      }
      appendLine(
          report,
          "Video: %s, %s; %llu start(s) and %llu idle power-down(s) for clients; %zu+%zu+%zu "
          "submission(s) pending; UVD_POWER_STATUS %08x, UVD_PGFSM_STATUS %08x",
          videoPowered_ ? "on" : "off", watchingVideo_ ? "being watched" : "not watched",
          static_cast<unsigned long long>(videoWakes_),
          static_cast<unsigned long long>(videoSleeps_), video[0], video[1], video[2],
          mmio_.read(kUvdPowerStatus), mmio_.read(kUvdPgfsmStatus));
    } else {
      appendLine(report, "Video: no engine");
    }

    Smu smu(mmio_);
    auto clock = smu.send(smu10::kGetGfxclkFrequency);
    auto fabric = smu.send(smu10::kGetFclkFrequency);
    auto minimum = smu.send(smu10::kGetMinGfxclkFrequency);
    auto maximum = smu.send(smu10::kGetMaxGfxclkFrequency);
    auto busy = graphicsBusy();
    appendLine(report, "Clocks: graphics %u MHz of %u-%u, %s busy; fabric %u MHz",
               clock.ok() ? clock.value : 0, minimum.ok() ? minimum.value : 0,
               maximum.ok() ? maximum.value : 0,
               busy ? (std::to_string(*busy) + "%").c_str() : "unknown",
               fabric.ok() ? fabric.value : 0);
    appendLine(report, "Clock limits: %s",
               clockLimits_ ? clockLimits_->describe().c_str() : "as firmware set them");
    appendLine(report, "Contexts: %zu", server_ ? server_->contextCount() : size_t{0});
    appendLine(report, "Hangs: %llu reset(s), %llu ended by killing a context's waves",
               static_cast<unsigned long long>(resetCount_),
               static_cast<unsigned long long>(wavesKilled_));
    appendLine(report, "Compute queue: started again %llu time(s) after GFXOFF lost it",
               static_cast<unsigned long long>(computeRestarts_));
    return report;
  }

  // While the video engine is powered: powers it down once none of its rings has had work for
  // kVideoIdle, as vcn_v1_0_idle_work_handler does.
  base::Task watchVideo() {
    auto timer = base::Timer::create();
    while (videoPowered_) {
      auto now = std::chrono::steady_clock::now();
      if (std::any_of(videoSubmitters_.begin(), videoSubmitters_.end(),
                      [](const auto &submitter) { return submitter && submitter->pending(); })) {
        videoLastUse_ = now;
      }
      auto due = videoLastUse_ + kVideoIdle;
      if (now >= due) {
        sleepVideo();
        // The first is logged, with the power registers, which answer while it is down, so the
        // log says whether it powers down after a client's work.
        if (++videoSleeps_ == 1) {
          base::logInfo("The video engine powered down after a second idle: UVD_POWER_STATUS "
                        "%08x, UVD_PGFSM_STATUS %08x.",
                        read(kUvdPowerStatus), read(kUvdPgfsmStatus));
        } else {
          base::logDebug("The video engine powered down after a second idle (%llu times so far).",
                         static_cast<unsigned long long>(videoSleeps_));
        }
        break;
      }
      timer.setAfter(std::chrono::duration_cast<std::chrono::microseconds>(due - now));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    watchingVideo_ = false;
  }

  void reportVideo() const {
    if (vcn_) {
      vcn_->report([](const Vcn::Report &entry) {
        base::logError("  %-28s %08x", entry.reg->name, entry.value);
      });
    }
    if (hub_) {
      auto fault = hub_->lastFault();
      base::logError("  MMHUB fault status %08x at GPU %llx", fault.status,
                     static_cast<unsigned long long>(fault.address));
    }
  }

  // The video engine, as vcn_v1_0_hw_init and amdgpu's indirect buffer tests check it, in VMID 0:
  // powered up and started, each ring's test, then the decoder creating and destroying a session
  // from messages in memory and each encoder opening and closing one, each submission waited for
  // through its trap's interrupt; then stopped and powered down until a client needs it. A failure
  // leaves the GPU without the video engine and nothing else. True if every step passed.
  base::Async<bool> checkVideo() {
    if (!vcnFirmware_) {
      co_return false;
    }
    // The tiling configuration amdgpu tells the engine, GB_ADDR_CONFIG after the golden settings.
    auto addressConfig = read(kGbAddrConfig);
    vcn_.emplace(mmio_, videoMemory(), addressConfig);
    auto &vcn = *vcn_;
    base::logInfo("Powering the video engine up and starting it, with its firmware at GPU %llx "
                  "and address configuration %08x.",
                  static_cast<unsigned long long>(vcnFirmware_), addressConfig);
    // Only the power registers answer while the engine is powered down.
    for (const auto *reg : {&kUvdPowerStatus, &kUvdPgfsmStatus}) {
      dump(*reg);
    }
    // The VCPU's stack and context are cleared once, before the firmware's first start, as
    // amdgpu_vcn_resume clears them at init. Every later start keeps what the firmware left there:
    // on the laptop, a start after powering down with them cleared again never reported idle.
    auto memory = videoMemory();
    memset(const_cast<uint8_t *>(memory.stack.cpu), 0, memory.stack.size);
    memset(const_cast<uint8_t *>(memory.context.cpu), 0, memory.context.size);
    publish();
    base::logSync();
    auto started = std::chrono::steady_clock::now();
    if (!startVideo()) {
      vcn_.reset();
      co_return false;
    }
    base::logInfo("The video engine started in %lld ms.",
                  static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - started)
                                             .count()));
    for (const auto *reg : {&kUvdPowerStatus, &kUvdPgfsmStatus, &kUvdStatus, &kUvdSoftReset}) {
      dump(*reg);
    }

    videoPowered_ = true;
    auto fail = [this](const char *what) {
      base::logError("%s; there will be no video engine.", what);
      reportVideo();
      sleepVideo();
      for (auto &submitter : videoSubmitters_) {
        submitter.reset();
      }
      vcn_.reset();
    };

    base::logInfo("Writing UVD_SCRATCH9 through the video decode ring.");
    base::logSync();
    if (!vcn.testDecodeRing()) {
      fail("The video decode ring did not write UVD_SCRATCH9");
      co_return false;
    }
    // The encoder serves clients only if every check of it passes; without it the engine decodes
    // alone.
    auto encoding = true;
    for (unsigned index = 0; index < Vcn::kEncodeRings; ++index) {
      base::logInfo("Ending video encode ring %u.", index);
      base::logSync();
      if (!vcn.testEncodeRing(index)) {
        base::logError("Video encode ring %u did not move its read pointer; the video engine will "
                       "decode alone.",
                       index);
        reportVideo();
        encoding = false;
        break;
      }
    }

    // Session 1's messages, indirect buffers and session buffer, in the work area.
    constexpr uint32_t kSession = 1;
    auto messages = carveOut(work_ + kVcnMessageOffset, 2 * kPspPage);
    auto indirect = carveOut(work_ + kVcnIndirectOffset, kPspPage);
    auto session = carveOut(work_ + kVcnSessionOffset, Vcn::kEncodeSessionSize);
    for (const auto *range : {&messages, &indirect, &session}) {
      memset(const_cast<uint8_t *>(range->cpu), 0, range->size);
    }
    writeDwords(messages.cpu, Vcn::decodeCreateMessage(kSession));
    writeDwords(messages.cpu + kPspPage, Vcn::decodeDestroyMessage(kSession));

    // Each test's indirect buffer in its own 256-byte slot, as amdgpu aligns indirect buffers.
    constexpr uint64_t kSlot = 0x100;
    auto place = [&](size_t slot, std::span<const uint32_t> dwords) {
      writeDwords(indirect.cpu + slot * kSlot, dwords);
      return IndirectBuffer{indirect.gpu + slot * kSlot, static_cast<uint32_t>(dwords.size())};
    };
    struct Test {
      const char *what;
      Vcn::Ring *ring;
      Counted *traps;
      IndirectBuffer buffer;
      // Which encode ring, for an encoder's test.
      std::optional<unsigned> encoder;
    };
    std::vector<Test> tests = {
        {"a decode session's creation", &vcn.decode(), &vcnTraps_[0],
         place(0, vcn.decodeIndirect(messages.gpu))},
        {"its destruction", &vcn.decode(), &vcnTraps_[0],
         place(1, vcn.decodeIndirect(messages.gpu + kPspPage))},
    };
    for (unsigned index = 0; encoding && (index < Vcn::kEncodeRings); ++index) {
      tests.push_back(
          {"an encode session's initialization", &vcn.encode(index), &vcnTraps_[1 + index],
           place(2 + 2 * index, Vcn::encodeIndirect(kSession, session.gpu, Vcn::kEncodeInitialize)),
           index});
      tests.push_back(
          {"its closing", &vcn.encode(index), &vcnTraps_[1 + index],
           place(3 + 2 * index, Vcn::encodeIndirect(kSession, session.gpu, Vcn::kEncodeClose)),
           index});
    }
    publish();

    for (const auto &test : tests) {
      auto before = test.traps->count;
      base::logInfo("Having the video engine run %s from an indirect buffer at GPU %llx.",
                    test.what, static_cast<unsigned long long>(test.buffer.address));
      base::logSync();
      auto submitted = std::chrono::steady_clock::now();
      auto fence = test.ring->submit(Submission{.vmid = 0, .buffers = {&test.buffer, 1}});
      auto arrived = co_await waitForMore(*test.traps, before);
      auto completed = test.ring->completed();
      if (!arrived || (completed != fence)) {
        base::logError("  Fence %x: its trap %s; the ring's fence reads %x.", fence,
                       arrived ? "arrived" : "did not arrive", completed);
        if (!test.encoder) {
          fail("The video engine did not finish a check");
          co_return false;
        }
        // The decoder has passed its checks, which ran first. The encoder's failure leaves the
        // engine decoding alone, started again so nothing of the encoder's stall remains.
        base::logError("The video encoder did not finish a check; the video engine will decode "
                       "alone.");
        reportVideo();
        reportEncodeRing(vcn.encode(*test.encoder), test.buffer);
        encoding = false;
        stopVideo();
        if (!startVideo()) {
          fail("The video engine did not start again after its encoder's failure");
          co_return false;
        }
        break;
      }
      base::logInfo("  Its trap arrived %lld us after submission, with fence %x written.",
                    static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                                               test.traps->last - submitted)
                                               .count()),
                    fence);
    }

    // The rings as clients reach them: a submitter for each on the MMHUB, which wakes the engine
    // first, then the same sessions run in a client's VMID.
    for (unsigned index = 0; index < (encoding ? kVideoRings : 1); ++index) {
      auto &ring = index ? static_cast<Vcn::Ring &>(vcn.encode(index - 1))
                         : static_cast<Vcn::Ring &>(vcn.decode());
      videoSubmitters_[index].emplace(ring, *hub_, kVideoInvalidationEngines[index]);
      videoSubmitters_[index]->onWake([this] { return wakeVideo(); });
      // The VCPU never finished a register command on the laptop, which a ring's own flush is.
      videoSubmitters_[index]->flushFromProcessor();
    }
    if (!(co_await checkVideoContext())) {
      fail("The video engine did not run a client's work");
      co_return false;
    }

    sleepVideo();
    // So a client's first power-up is logged as the check's was.
    videoWakes_ = 0;
    base::logInfo("The video engine passed its checks%s and is powered down until a client "
                  "needs it.",
                  videoSubmitters_[1] ? "" : " for decoding");
    co_return true;
  }

  // After an encode ring stalled: its pointers, and its commands from where the engine stopped
  // reading to where the driver last wrote, then the indirect buffer it was given.
  void reportEncodeRing(const Vcn::EncodeRing &ring, const IndirectBuffer &buffer) const {
    auto read = ring.readPointer();
    auto written = ring.writePointer() % ring.capacity();
    base::logError("  The encode ring read to dword %llx of %llx written:",
                   static_cast<unsigned long long>(read), static_cast<unsigned long long>(written));
    auto count = (written + ring.capacity() - read) % ring.capacity();
    for (uint64_t offset = 0; offset < std::min<uint64_t>(count, 32); offset += 8) {
      std::string line;
      for (uint64_t index = offset; index < std::min<uint64_t>(count, offset + 8); ++index) {
        char word[12];
        snprintf(word, sizeof(word), " %08x", ring.at(read + index));
        line += word;
      }
      base::logError("    %04llx:%s", static_cast<unsigned long long>(read + offset), line.c_str());
    }
    base::logError("  Its indirect buffer at GPU %llx, %u dwords.",
                   static_cast<unsigned long long>(buffer.address), buffer.dwords);
  }

  // Sessions run on the video engine's submitters in the check's context, VMID 1, as a client's
  // would: a decode session created and destroyed, and an encode session initialized and closed,
  // from buffers the context maps. Before each ring's first submission the driver flushes the VMID
  // on the MMHUB, and each completes on the context's progress page with no fault. Then the engine
  // is powered down and the same sessions run again, the first submission starting it as a
  // client's does after it has idled, which is the start clients depend on. False, after a report,
  // if one does not.
  base::Async<bool> checkVideoContext() {
    auto &context = *context_;
    using Heap = Buffer::Heap;
    constexpr uint32_t kSession = 2;
    auto indirectAddress = kProcessBase + kProcessVideoIndirectOffset;
    auto messageAddress = kProcessBase + kProcessVideoMessageOffset;
    auto sessionAddress = kProcessBase + kProcessVideoSessionOffset;
    auto *indirect = context.allocate(Heap::kVram, kPspPage);
    auto *messages = context.allocate(Heap::kVram, 2 * kPspPage);
    auto *session = context.allocate(Heap::kVram, Vcn::kEncodeSessionSize);
    if (!indirect || !messages || !session ||
        !context.map(indirectAddress, *indirect, 0, indirect->size()) ||
        !context.map(messageAddress, *messages, 0, messages->size()) ||
        !context.map(sessionAddress, *session, 0, session->size())) {
      base::logError("The check's context could not map the video engine's buffers.");
      co_return false;
    }
    writeDwords(messages->cpu(), Vcn::decodeCreateMessage(kSession));
    writeDwords(messages->cpu() + kPspPage, Vcn::decodeDestroyMessage(kSession));

    constexpr uint64_t kSlot = 0x100;
    auto place = [&](size_t slot, std::span<const uint32_t> dwords) {
      writeDwords(indirect->cpu() + slot * kSlot, dwords);
      return IndirectBuffer{indirectAddress + slot * kSlot, static_cast<uint32_t>(dwords.size())};
    };
    const VideoRound rounds[] = {
        {"creates a decode session", 0, place(0, vcn_->decodeIndirect(messageAddress)), true},
        {"destroys it", 0, place(1, vcn_->decodeIndirect(messageAddress + kPspPage)), false},
        {"initializes an encode session", 1,
         place(2, Vcn::encodeIndirect(kSession, sessionAddress, Vcn::kEncodeInitialize)), true},
        {"closes it", 1, place(3, Vcn::encodeIndirect(kSession, sessionAddress, Vcn::kEncodeClose)),
         false},
    };
    publish();

    for (unsigned pass = 0; pass < 2; ++pass) {
      if (pass) {
        base::logInfo("Powering the video engine down, for the next submission to start it again.");
        sleepVideo();
      }
      if (!(co_await runVideoRounds(context, rounds))) {
        co_return false;
      }
    }
    co_return true;
  }

  struct VideoRound {
    const char *what;
    unsigned ring;
    IndirectBuffer buffer;
    bool flush;
  };

  // Runs each round on its ring's submitter, skipping rings without one. An encoder's failure, once
  // the decoder's rounds have passed, drops the encode rings, leaving the engine decoding alone.
  base::Async<bool> runVideoRounds(Context &context, std::span<const VideoRound> rounds) {
    for (const auto &round : rounds) {
      if (!videoSubmitters_[round.ring]) {
        continue;
      }
      auto timeline = kVideoDecodeTimeline + round.ring;
      auto &submitter = *videoSubmitters_[round.ring];
      auto &traps = vcnTraps_[round.ring];
      auto before = traps.count;
      auto faultsBefore = faults_.count;
      base::logInfo("The video engine %s in VMID %u, from GPU %llx.", round.what, context.vmid(),
                    static_cast<unsigned long long>(round.buffer.address));
      base::logSync();
      auto submitted = std::chrono::steady_clock::now();
      auto result = submitter.submit(context, timeline, {&round.buffer, 1});
      if (result.refused != Submitter::Refused::kNone) {
        base::logError("  The submission was refused: %s.", Submitter::describe(result.refused));
        co_return false;
      }
      auto arrived = co_await waitForMore(traps, before);
      auto reported = context.progress().completed[timeline];
      auto fault = hub_->lastFault();
      if (!arrived || (reported != result.sequence) || (faults_.count != faultsBefore)) {
        base::logError("  Sequence %u on timeline %u: its trap %s, the progress page reports %u, "
                       "%llu faults since; MMHUB fault status %08x at GPU %llx.",
                       result.sequence, timeline, arrived ? "arrived" : "did not arrive", reported,
                       static_cast<unsigned long long>(faults_.count - faultsBefore), fault.status,
                       static_cast<unsigned long long>(fault.address));
        if (round.ring == 0) {
          co_return false;
        }
        // The decoder's rounds ran first. Without the encoder the engine decodes alone; it is
        // powered down next, and the next submission starts it afresh.
        base::logError("The video encoder did not run a client's work; the video engine will "
                       "decode alone.");
        reportVideo();
        reportEncodeRing(vcn_->encode(round.ring - 1), round.buffer);
        for (unsigned index = 1; index < kVideoRings; ++index) {
          videoSubmitters_[index].reset();
        }
        co_return true;
      }
      if (result.flushed != round.flush) {
        base::logError("  It completed %s a VM flush, expected %s.",
                       result.flushed ? "with" : "without", round.flush ? "with" : "without");
        co_return false;
      }
      base::logInfo("  Completed %lld us after submission, %s a VM flush.",
                    static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
                                               traps.last - submitted)
                                               .count()),
                    result.flushed ? "with" : "without");
    }
    co_return true;
  }

  // Sets up the kernel interface queue as gfx_v9_0_kiq_init_queue does, and has it write one
  // fence, polled, since its pipe's interrupts are off. False if the fence does not come.
  base::Async<bool> startInterfaceQueue() {
    ComputeQueue::Memory memory{
        .ring = carveOut(work_ + kKiqRingOffset, kComputeRingSize),
        .writeback = carveOut(work_ + kKiqWritebackOffset, kPspPage),
        .mqd = carveOut(work_ + kKiqMqdOffset, kPspPage),
        .eop = carveOut(work_ + kKiqEopOffset, ComputeQueue::kEopSize),
    };
    kiq_.emplace(mmio_, memory, kKiqMe, kKiqPipe, kKiqQueue, 0,
                 doorbells_ + size_t{kKiqDoorbellIndex} * 4, kKiqDoorbellIndex);
    base::logInfo("Starting the kernel interface queue (MEC %u, pipe %u, queue %u) at GPU %llx, "
                  "doorbell %u.",
                  kKiqMe, kKiqPipe, kKiqQueue, static_cast<unsigned long long>(memory.ring.gpu),
                  kKiqDoorbellIndex);
    base::logSync();
    kiq_->makeInterfaceQueue();
    kiq_->start();
    dump(kRlcCpSchedulers);
    reportComputeState(*kiq_, false);
    auto value = kiq_->signal();
    if (!(co_await waitForSignal(*kiq_, value))) {
      base::logError("The kernel interface queue did not write its fence.");
      reportCompute(*kiq_);
      co_return false;
    }
    base::logInfo("The kernel interface queue wrote its fence.");
    co_return true;
  }

  // Polls up to kInterruptTimeout for `queue`'s fence to reach `value`. True if it did.
  base::Async<bool> waitForSignal(const ComputeQueue &queue, uint32_t value) {
    auto timer = base::Timer::create();
    auto deadline = std::chrono::steady_clock::now() + kInterruptTimeout;
    while (!queue.signalled(value) && (std::chrono::steady_clock::now() < deadline)) {
      timer.setAfter(std::chrono::microseconds(kInterruptPollMicroseconds));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    co_return queue.signalled(value);
  }

  // Waits up to kInterruptTimeout for the pump to count more than `before` of `counted`. True if
  // it did.
  base::Async<bool> waitForMore(const Counted &counted, uint64_t before) {
    auto timer = base::Timer::create();
    auto deadline = std::chrono::steady_clock::now() + kInterruptTimeout;
    while ((counted.count == before) && (std::chrono::steady_clock::now() < deadline)) {
      timer.setAfter(std::chrono::microseconds(kInterruptPollMicroseconds));
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    co_return counted.count != before;
  }

  // Maps each page of the system memory buffer after kProcessSystemOffset as kSystemPages says.
  bool mapSystemPages(Context &context) {
    for (size_t index = 0; index < std::size(kSystemPages); ++index) {
      if (!context.map(kProcessBase + kProcessSystemOffset + index * kPspPage, *systemBuffer_,
                       index * kPspPage, kPspPage, kSystemPages[index].flags)) {
        return false;
      }
    }
    return true;
  }

  // The frame buffer memory to leave to firmware, as gmc_v9_0_get_vbios_fb_size and
  // amdgpu_gmc_get_vbios_allocations size it on Raven: the scanout's viewport at 4 bytes a pixel,
  // or all of kVgaAllocation if the display is in VGA mode, and never less than that.
  uint64_t firmwareFrameBufferSize() const {
    if (read(kD1VgaControl) & kD1VgaModeEnable) {
      return kVgaAllocation;
    }
    auto viewport = read(kHubp0PriViewportDimension);
    auto width = uint64_t{viewport & kViewportWidthMask};
    auto height = uint64_t{(viewport & kViewportHeightMask) >> kViewportHeightShift};
    return std::max(width * height * 4, kVgaAllocation);
  }

  // The frame buffer heap, between the memory firmware keeps and the driver's own structures.
  // False if nothing is left between them.
  bool startHeap() {
    auto memory = frameBuffer();
    auto first = alignUp(firmwareFrameBufferSize(), CarveOutHeap::kPageSize);
    auto end = memory.size - kTmrSize - kWorkSize;
    if (first >= end) {
      base::logError("No frame buffer heap: firmware keeps %llu MB of the %llu MB carve-out.",
                     static_cast<unsigned long long>(first >> 20),
                     static_cast<unsigned long long>(memory.size >> 20));
      return false;
    }
    heap_.emplace(carveOut(0, memory.size), first, end - first);
    giveCursorMemory();
    startLighting();
    base::logInfo("Frame buffer heap: %llu MB from %llu MB, leaving firmware %llu KB.",
                  static_cast<unsigned long long>((end - first) >> 20),
                  static_cast<unsigned long long>(first >> 20),
                  static_cast<unsigned long long>(first >> 10));
    return true;
  }

  // A context on the GFXHUB whose buffers hold a compute queue's ring, writeback page and
  // end-of-pipe buffer at kProcessBase, and a page of system memory, then the queue started in its
  // VMID. False if the heap, a VMID or the context's memory is not there, or the hub does not
  // acknowledge a flush.
  bool startTranslated() {
    if (!startHeap()) {
      return false;
    }
    const char *reason = nullptr;
    context_ =
        Context::create(*gfxHub_, &*hub_, *heap_, gfxVmids_, kDriverLimits, access_, {}, reason);
    if (!context_) {
      base::logError("Not starting the VMID 1 queue: no context, since %s.", reason);
      return false;
    }
    auto &context = *context_;

    using Heap = Buffer::Heap;
    auto *ring = context.allocate(Heap::kVram, kComputeRingSize);
    auto *writeback = context.allocate(Heap::kVram, kPspPage);
    auto *eop = context.allocate(Heap::kVram, ComputeQueue::kEopSize);
    systemBuffer_ = context.allocate(Heap::kGtt, std::size(kSystemPages) * kPspPage);
    if (!ring || !writeback || !eop || !systemBuffer_) {
      base::logError("Not starting the VMID 1 queue: its buffers were not allocated.");
      return false;
    }
    if (!context.map(kProcessBase + kProcessRingOffset, *ring, 0, ring->size()) ||
        !context.map(kProcessBase + kProcessWritebackOffset, *writeback, 0, writeback->size()) ||
        !context.map(kProcessBase + kProcessEopOffset, *eop, 0, eop->size()) ||
        !mapSystemPages(context)) {
      base::logError("Not starting the VMID 1 queue: its page tables do not fit.");
      return false;
    }

    base::logInfo("Context in VMID %u on the GFXHUB: %zu pages of tables, %llu KB of frame "
                  "buffer and %llu KB of system memory mapped from GPU %llx.",
                  context.vmid(), context.tablePages(),
                  static_cast<unsigned long long>(context.used(Heap::kVram) >> 10),
                  static_cast<unsigned long long>(context.used(Heap::kGtt) >> 10),
                  static_cast<unsigned long long>(kProcessBase));
    base::logSync();
    if (!context.flush()) {
      base::logError("The GFXHUB did not acknowledge VMID %u's flush.", context.vmid());
      return false;
    }
    dump(kGcContext1Cntl);

    // The driver reaches each buffer through its own mapping; the queue sees them at kProcessBase.
    auto at = [](const Buffer &buffer, uint64_t address) {
      return CarveOutRange{buffer.cpu(), address, 0, buffer.size()};
    };
    ComputeQueue::Memory memory{
        .ring = at(*ring, kProcessBase + kProcessRingOffset),
        .writeback = at(*writeback, kProcessBase + kProcessWritebackOffset),
        .mqd = carveOut(work_ + kTranslatedMqdOffset, kPspPage),
        .eop = at(*eop, kProcessBase + kProcessEopOffset),
    };
    translated_.emplace(mmio_, memory, kComputeMe, kComputePipe, kTranslatedQueue, context.vmid(),
                        doorbells_ + size_t{kTranslatedDoorbellIndex} * 4,
                        kTranslatedDoorbellIndex);
    base::logInfo("Starting a compute queue (MEC %u, pipe %u, queue %u) in VMID %u.", kComputeMe,
                  kComputePipe, kTranslatedQueue, context.vmid());
    base::logSync();
    translated_->start();
    reportComputeState(*translated_, false);
    return true;
  }

  // Maps the doorbell BAR, then sets up the compute queue as amdgpu sets up its kernel interface
  // queue. False if the BAR is missing.
  base::Async<bool> startCompute() {
    auto request = manager_->regionRequest();
    request.setIndex(1 + kDoorbellBar);
    auto response = co_await request.send();
    if (!response.ok() || !response.results().getSize()) {
      base::logError("Not starting a compute queue: the doorbell BAR was not published.");
      co_return false;
    }

    auto offset = static_cast<size_t>(response.results().getOffset());
    auto size = static_cast<size_t>(response.results().getSize());
    auto rounded = alignUp(offset + size, kPageSize);
    doorbellPages_ = base::Pageset(response.handles.pages.release());
    doorbellMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    doorbells_ = reinterpret_cast<volatile uint8_t *>(doorbellMapping_.map(
                     doorbellPages_, rounded, MemoryPermissions::kReadWrite,
                     MemoryCache::kStrongUncacheable, 0, doorbellMapping_.start())) +
                 offset;

    ComputeQueue::Memory memory{
        .ring = carveOut(work_ + kComputeRingOffset, kComputeRingSize),
        .writeback = carveOut(work_ + kComputeWritebackOffset, kPspPage),
        .mqd = carveOut(work_ + kMqdOffset, kPspPage),
        .eop = carveOut(work_ + kEopOffset, ComputeQueue::kEopSize),
    };
    compute_.emplace(mmio_, memory, kComputeMe, kComputePipe, kComputeQueue, 0,
                     doorbells_ + size_t{kComputeDoorbellIndex} * 4, kComputeDoorbellIndex);
    base::logInfo("Starting a compute queue (MEC %u, pipe %u, queue %u) at GPU %llx, doorbell %u "
                  "of %zu KB.",
                  kComputeMe, kComputePipe, kComputeQueue,
                  static_cast<unsigned long long>(memory.ring.gpu), kComputeDoorbellIndex,
                  size >> 10);
    for (const auto *reg : {&kRccDoorbellAperEn, &kCpMecCntl, &kGcCpPqStatus}) {
      dump(*reg);
    }
    base::logSync();
    compute_->start();
    reportComputeState(*compute_, false);
    co_return true;
  }

  // Watches clients' submissions while any ring has some pending, and ends when none does; the
  // next submission starts it again. A submission pending longer than kOverdueSubmission has its
  // ring's state logged once, and the ring retires what it has finished: anything that retires then
  // had its fence written without an interrupt reaching the pump. A ring that has finished nothing
  // for kHangTimeout, while not held for a suspend or a reset, has the GPU reset.
  base::Task watchSubmissions() {
    auto timer = base::Timer::create();
    auto busy = [this] {
      auto all = submitters();
      return std::any_of(all.begin(), all.end(), [](Submitter *s) { return s->pending() != 0; });
    };
    while (busy()) {
      timer.setAfter(std::chrono::microseconds(kOverdueCheckMicroseconds));
      (void)co_await base::Awaitable(executor_, timer.handle());
      reportOverdue("graphics ring", *gfxSubmitter_, endOfPipes_,
                    [this](const Submitter::Overdue &overdue) {
                      reportGraphics(*gfx_);
                      reportIndirectBuffers(overdue);
                    });
      reportOverdue("compute queue", *computeSubmitter_, computeEndOfPipes_,
                    [this](const Submitter::Overdue &) { reportCompute(*compute_); });
      for (unsigned index = 0; index < kVideoRings; ++index) {
        if (videoSubmitters_[index]) {
          reportOverdue(kVideoRingNames[index], *videoSubmitters_[index], vcnTraps_[index],
                        [this](const Submitter::Overdue &) { reportVideo(); });
        }
      }

      for (auto [ring, submitter] : rings()) {
        if (resetAsked_ || resetting_ || submitter->held()) {
          break;
        }
        // Retired first, so an interrupt that never came is not taken for a hang.
        auto before = submitter->pending();
        submitter->retire();
        if ((submitter->pending() != before) && server_) {
          server_->retired();
        }
        auto stalled = submitter->stalled();
        if (stalled < kHangTimeout) {
          continue;
        }
        auto *oldest = submitter->oldest();
        auto shaders = (submitter == &*gfxSubmitter_) || (submitter == &*computeSubmitter_);
        if (shaders && oldest && stopWaves(ring, *submitter, *oldest)) {
          continue;
        }
        char why[160];
        snprintf(why, sizeof(why),
                 "the %s has finished none of its %zu submissions in %lld ms, the oldest VMID "
                 "%u's",
                 ring, submitter->pending(),
                 static_cast<long long>(
                     std::chrono::duration_cast<std::chrono::milliseconds>(stalled).count()),
                 oldest ? oldest->vmid() : 0);
        requestReset(why, oldest);
        break;
      }
    }
    watchingSubmissions_ = false;
  }

  // amdgpu_ring_soft_recovery on a ring that runs shaders: the waves of `context`, whose submission
  // the ring is stuck on, killed again and again for up to kWaveKillTime, until the ring retires
  // something, which is enough when a shader never ends. The context is lost, since its work did
  // not finish. True if the ring went on; if not, it is waiting for something else, and only a
  // reset helps.
  bool stopWaves(const char *ring, Submitter &submitter, Context &context) {
    auto vmid = context.vmid();
    // A graphics engine that answers no register is off, not running waves, and on the laptop a
    // write to SQ_CMD then hung the machine.
    if (read(kGrbmStatus) == 0xffffffff) {
      base::logWarning("The %s has finished nothing, and the graphics engine answers no register.",
                       ring);
      return false;
    }
    base::logWarning(
        "The %s has finished nothing for %lld ms; killing VMID %u's waves.", ring,
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(submitter.stalled()).count()),
        vmid);
    base::logSync();
    auto deadline = std::chrono::steady_clock::now() + kWaveKillTime;
    do {
      gfx_->killWaves(vmid);
      submitter.retire();
      if (submitter.stalled() < kHangTimeout) {
        ++wavesKilled_;
        base::logWarning("Killing VMID %u's waves let the %s go on; its context is lost.", vmid,
                         ring);
        if (&submitter == &*computeSubmitter_) {
          computeWavesKilled_ = true;
        }
        context.lose();
        if (server_) {
          server_->retired();
        }
        return true;
      }
    } while (std::chrono::steady_clock::now() < deadline);
    base::logWarning("Killing VMID %u's waves did not let the %s go on.", vmid, ring);
    return false;
  }

  void reportOverdue(const char *ring, Submitter &submitter, const Counted &endOfPipes,
                     const std::function<void(const Submitter::Overdue &)> &report) {
    auto overdue = submitter.overdue(kOverdueSubmission);
    if (!overdue) {
      return;
    }
    base::logWarning(
        "The %s's oldest submission (fence %x, timeline %u sequence %u) has waited %lld ms; the "
        "ring reports fence %x, %zu submission(s) pending; %llu interrupts, %llu entries, %llu "
        "end-of-pipe from this ring.",
        ring, overdue->fence, overdue->timeline, overdue->sequence,
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(overdue->waited).count()),
        overdue->completed, overdue->pending, static_cast<unsigned long long>(interrupts_),
        static_cast<unsigned long long>(entries_),
        static_cast<unsigned long long>(endOfPipes.count));
    report(*overdue);
    auto before = submitter.pending();
    submitter.retire();
    base::logWarning("  Retiring without an interrupt retired %zu of %zu.",
                     before - submitter.pending(), before);
    if ((submitter.pending() != before) && server_) {
      server_->retired();
    }
  }

  // Where in a stuck submission's indirect buffers the CP is, sampled a few times so a loop can be
  // told from a stall, and the dwords there and at the end of each, where a chain to the next one
  // is.
  void reportIndirectBuffers(const Submitter::Overdue &overdue) const {
    auto ib = [this](const Register &lo, const Register &hi) {
      return (uint64_t{mmio_.read(hi) & 0xffff} << 32) | mmio_.read(lo);
    };
    std::vector<std::pair<uint64_t, uint32_t>> seen;
    for (unsigned sample = 1; sample <= 6; ++sample) {
      auto ib1 = ib(kGcCpIb1BaseLo, kGcCpIb1BaseHi);
      auto ib1Size = mmio_.read(kGcCpIb1Bufsz);
      auto ib2 = ib(kGcCpIb2BaseLo, kGcCpIb2BaseHi);
      auto ib2Size = mmio_.read(kGcCpIb2Bufsz);
      base::logError("  IB sample %u: IB1 %llx size %x (command %x, offset %x); IB2 %llx size %x "
                     "(command %x, offset %x); PFP %x, ME %x, PFP header %08x",
                     sample, static_cast<unsigned long long>(ib1), ib1Size,
                     mmio_.read(kGcCpIb1CmdBufsz), mmio_.read(kGcCpIb1Offset),
                     static_cast<unsigned long long>(ib2), ib2Size, mmio_.read(kGcCpIb2CmdBufsz),
                     mmio_.read(kGcCpIb2Offset), mmio_.read(kGcCpPfpInstrPntr),
                     mmio_.read(kGcCpMeInstrPntr), mmio_.read(kGcCpPfpHeaderDump));
      for (auto [address, size] : {std::pair{ib1, ib1Size}, std::pair{ib2, ib2Size}}) {
        if (address && size && (seen.size() < 4) &&
            std::find(seen.begin(), seen.end(), std::pair{address, size}) == seen.end()) {
          seen.push_back({address, size});
        }
      }
      usleep(2000);
    }
    // The last of what was written to the ring, which holds the stuck submission and where the CP
    // read to, less rows of padding, and what each of the ring's own waits is waiting on: the fence
    // in memory, and the VMID's invalidation.
    constexpr uint64_t kRingTail = 0x400;
    constexpr uint32_t kRingNop = 0xffff1000;
    auto end = gfx_->writePointer();
    auto from = (end > kRingTail) ? ((end - kRingTail) & ~uint64_t{7}) : 0;
    base::logError("  Ring at %llx to %llx, padding left out; fence in memory %x; "
                   "PWR_MISC_CNTL_STATUS %08x.",
                   static_cast<unsigned long long>(from), static_cast<unsigned long long>(end),
                   gfx_->completed(), mmio_.read(kPwrMiscCntlStatus));
    for (auto at = from; at < end; at += 8) {
      char text[8 * 9 + 1] = {};
      bool padding = true;
      for (uint32_t i = 0; i < 8; ++i) {
        auto dword = gfx_->ringDword(at + i);
        padding = padding && (dword == kRingNop);
        snprintf(text + i * 9, 10, " %08x", dword);
      }
      if (!padding) {
        base::logError("    ring %04llx:%s", static_cast<unsigned long long>(at), text);
      }
    }
    if (overdue.context) {
      auto vmid = overdue.context->vmid();
      auto flush =
          overdue.context->hub().ringFlush(vmid, overdue.context->root(), kGfxInvalidationEngine);
      base::logError("  VMID %u: invalidation request [%x] %08x, acknowledge [%x] %08x (waits for "
                     "%08x); page table base [%x] %08x [%x] %08x, expected %llx.",
                     vmid, flush.request, mmio_.readIndex(flush.request), flush.acknowledge,
                     mmio_.readIndex(flush.acknowledge), 1u << vmid, flush.tableBaseLo,
                     mmio_.readIndex(flush.tableBaseLo), flush.tableBaseHi,
                     mmio_.readIndex(flush.tableBaseHi),
                     static_cast<unsigned long long>(flush.tableBase));
    }

    for (const auto &buffer : overdue.buffers) {
      base::logError("  Submitted IB %llx, %x dwords.",
                     static_cast<unsigned long long>(buffer.address), buffer.dwords);
      seen.push_back({buffer.address, buffer.dwords});
    }
    if (!overdue.context) {
      return;
    }
    constexpr uint32_t kHead = 64;
    constexpr uint32_t kTail = 16;
    for (auto [address, size] : seen) {
      auto dump = [&](uint32_t from, uint32_t count) {
        for (uint32_t at = from; at < from + count; at += 8) {
          uint32_t dwords[8] = {};
          auto row = std::min<uint32_t>(8, from + count - at);
          if (!overdue.context->read(address + uint64_t{at} * 4, std::span(dwords, row))) {
            base::logError("    %llx+%x: not in the context's mappings",
                           static_cast<unsigned long long>(address), at);
            return;
          }
          char text[8 * 9 + 1] = {};
          for (uint32_t i = 0; i < row; ++i) {
            snprintf(text + i * 9, 10, " %08x", dwords[i]);
          }
          base::logError("    %llx+%03x:%s", static_cast<unsigned long long>(address), at, text);
        }
      };
      base::logError("  IB %llx, %x dwords:", static_cast<unsigned long long>(address), size);
      dump(0, std::min(size, kHead));
      if (size > kHead) {
        auto tail = std::max(kHead, size - kTail);
        dump(tail, size - tail);
      }
    }
  }

  void reportComputeState(const ComputeQueue &compute, bool error) const {
    auto state = compute.state();
    auto log = error ? base::logError : base::logInfo;
    log("  HQD active %x, VMID %x, MQD control %08x, read pointer %x (written back %x), write "
        "pointer %x (ours %llx), fence %x; doorbell control %08x, PQ control %08x, PQ status "
        "%08x, poll control %08x",
        state.active, state.vmid, state.mqdControl, state.rptr, state.writtenBackRptr, state.wptr,
        static_cast<unsigned long long>(compute.writePointer()), state.fence, state.doorbellControl,
        state.pqControl, state.pqStatus, state.pollControl);
  }

  void reportCompute(const ComputeQueue &compute) const {
    reportComputeState(compute, true);
    reportQueueChanges(compute, true);
    for (const auto *reg :
         {&kCpMecCntl, &kRccDoorbellAperEn, &kGcCpCpcStatus, &kGcCpCpcBusyStat,
          &kGcCpCpcStalledStat1, &kGcCpMecMe1HeaderDump, &kGcCpMec1InstrPntr, &kGcCpMe1Pipe0IntCntl,
          &kGrbmStatus, &kGrbmStatus2, &kGcCpcUtcl1Status}) {
      dump(*reg);
    }
    auto fault = gfxHub_->lastFault();
    base::logError("  GFXHUB fault status %08x at GPU %llx", fault.status,
                   static_cast<unsigned long long>(fault.address));
    compute.reportMemory([](const char *line) { base::logError("  %s", line); });
  }

  // gfx_v9_0_hw_init's order, less the compute queues: the GFXHUB set up as the MMHUB was, the
  // golden settings and constants, the RLC restarted, and the graphics ring started and tested.
  // Each step that can hang is synced first. Raven2 is refused, since its RLC also needs a
  // save/restore list this driver does not build. True if the ring test passed.
  bool startGraphics() {
    if (&variant() == &kRaven2) {
      base::logWarning("Not starting the graphics engines: Raven2's RLC save/restore list is not "
                       "supported.");
      return false;
    }

    // smu10_init_power_gate_state, which amdgpu's power management runs before the graphics
    // engines start: the SMU hands graphics power gating to the RLC, setting PWR_MISC_CNTL_STATUS
    // and RLC_PG_CNTL. The RLC's restart below expects that; without it, the CP stalled in the
    // clear state with a register request pending (RSMU_RQ_PENDING).
    base::logInfo("Handing graphics power gating to the RLC (SetGfxCGPG).");
    for (const auto *reg : {&kGcRlcPgCntl, &kPwrMiscCntlStatus}) {
      dump(*reg);
    }
    base::logSync();
    Smu smu(mmio_);
    auto gating = smu.send(smu10::kSetGfxCgpg, 1);
    if (!gating.ok()) {
      base::logError("The SMU answered SetGfxCGPG with %s (%x).", Smu::describe(gating.response),
                     gating.response);
      return false;
    }
    for (const auto *reg : {&kGcRlcPgCntl, &kPwrMiscCntlStatus}) {
      dump(*reg);
    }

    auto memory = frameBuffer();
    base::logInfo("Enabling the GFXHUB's system aperture.");
    base::logSync();
    if (!gfxHub_) {
      gfxHub_.emplace(mmio_, kGfxhub);
    }
    gfxHub_->enableSystemDomain(memory.gpu, memory.gpu + memory.size - 1,
                                carveOut(work_ + kPageTableOffset, kPspPage),
                                carveOut(work_ + kDefaultPageOffset, kPspPage), false);
    if (!gfxHub_->flush()) {
      base::logError("The GFXHUB did not acknowledge a TLB flush.");
      return false;
    }

    Graphics::Memory gfxMemory{
        .ring = carveOut(work_ + kGfxRingOffset, kGfxRingSize),
        .writeback = carveOut(work_ + kGfxWritebackOffset, kPspPage),
        .clearState = carveOut(work_ + kClearStateOffset, kPspPage),
        .jumpTable = carveOut(work_ + kJumpTableOffset, Graphics::kJumpTableSize),
    };
    if (!gfx_) {
      gfx_.emplace(mmio_, gfxMemory);
    }
    auto &gfx = *gfx_;
    base::logInfo("Writing the graphics golden settings.");
    base::logSync();
    gfx.configure(false);

    std::vector<std::span<const uint8_t>> tables;
    for (const auto *name : {"ce", "pfp", "me", "mec", "mec2"}) {
      const auto *file = findFirmware(name);
      if (!file) {
        base::logError("Not starting the RLC: %s's firmware was not read.", name);
        return false;
      }
      auto offset = size_t{file->word(kCpJumpTableOffset)} * 4;
      auto size = size_t{file->word(kCpJumpTableSize)} * 4;
      auto table = file->slice(file->ucodeOffset() + offset, size);
      if (table.empty()) {
        base::logError("Not starting the RLC: %s's jump table is outside its file.", name);
        return false;
      }
      tables.push_back(table);
    }

    base::logInfo("Restarting the RLC with a %zu-byte clear state at GPU %llx.",
                  Graphics::clearStateSize(),
                  static_cast<unsigned long long>(gfxMemory.clearState.gpu));
    for (const auto *reg : {&kRlcCntl, &kGcRlcPgCntl, &kGcRlcGpmStat, &kPwrMiscCntlStatus,
                            &kGcRlcCgttMgcgOverride, &kGcRlcCgcgCglsCtrl3d, &kGcCpMemSlpCntl}) {
      dump(*reg);
    }
    base::logSync();
    if (!gfx.startRlc(tables)) {
      base::logError("Not starting the RLC: the jump tables or clear state do not fit.");
      return false;
    }

    base::logInfo("RLC started. Starting the graphics ring at GPU %llx.",
                  static_cast<unsigned long long>(gfxMemory.ring.gpu));
    for (const auto *reg :
         {&kRlcCntl, &kGcRlcPgCntl, &kGcRlcGpmStat, &kCpMeCntl, &kCpMecCntl, &kGrbmStatus}) {
      dump(*reg);
    }
    base::logSync();
    auto *doorbell = doorbells_ ? doorbells_ + size_t{kGraphicsDoorbellIndex} * 4 : nullptr;
    gfx.startRing(doorbell, kGraphicsDoorbellIndex);

    base::logInfo("Graphics ring started%s. Writing SCRATCH_REG0 through it.",
                  gfx.onDoorbell() ? " on its doorbell, which was rung before" : "");
    base::logSync();
    if (!gfx.testRing()) {
      base::logError("The CP did not write SCRATCH_REG0.");
      reportGraphics(gfx);
      for (const auto *reg : {&kGcCpRb0Wptr, &kGcCpRb0Cntl, &kGcCpRb0Base, &kGcCpRbDoorbellControl,
                              &kGcCpRbWptrPollCntl, &kGcRlcCgcgCglsCtrl, &kGcRlcCgttMgcgOverride,
                              &kGcRlcAutoPgCtrl}) {
        dump(*reg);
      }
      return false;
    }

    base::logInfo("The CP wrote SCRATCH_REG0.");
    return true;
  }

  // Before each client submission to the compute queue: GFXOFF powering the engine off loses the
  // queue (ComputeQueue::active), so GFXOFF is held off from the first submission until the queue
  // has nothing pending, and a queue found inactive under that hold is started again from empty,
  // as after waking. A queue that had a context's waves killed is started again from empty too,
  // once nothing is pending on it: on the laptop, the next submission after a kill sometimes never
  // had its fence written, though the CP had read all of it and had no end-of-pipe event left.
  bool wakeCompute() {
    holdGfxForCompute();
    if (computeWavesKilled_ && !computeSubmitter_->pending()) {
      computeWavesKilled_ = false;
      base::logInfo("Starting the compute queue again from empty after killing waves on it.");
      compute_->stop();
      restartCompute();
      return true;
    }
    if (compute_->active()) {
      return true;
    }
    if (++computeRestarts_ == 1) {
      base::logInfo("The compute queue was inactive, as GFXOFF leaves it; starting it again before "
                    "a submission.");
    } else {
      base::logDebug("Starting the compute queue again after GFXOFF (%llu times so far).",
                     static_cast<unsigned long long>(computeRestarts_));
    }
    restartCompute();
    return true;
  }

  // Starts the stopped or lost compute queue again from empty; whatever was pending on it is lost.
  void restartCompute() {
    compute_->start();
    compute_->enableInterrupts();
    if (computePolling_) {
      compute_->enablePolling();
    }
    if (auto lost = computeSubmitter_->restarted()) {
      base::logWarning("%zu submissions were lost with the compute queue, and their contexts with "
                       "them.",
                       lost);
      // Dropping them released the hold.
      holdGfxForCompute();
    }
  }

  void holdGfxForCompute() {
    if (gfxOff_ && !computeHoldsGfx_) {
      gfxOff_->hold();
      computeHoldsGfx_ = true;
    }
  }

  void releaseGfxForCompute() {
    if (computeHoldsGfx_) {
      gfxOff_->release();
      computeHoldsGfx_ = false;
    }
  }

  // What amdgpu's late init turns on, at bind once the checks are done and again whenever the
  // engines start again: the clock gating outside the engines, then the graphics ring moved to its
  // doorbell, graphics clock gating, power gating and GFXOFF. The graphics engine's part not with
  // gfxoff=0, nor while the engines run as a reset or amdgpucycle=1 restarted them, with the power
  // kept: on the laptop the graphics engine then went off and answered no register once these were
  // on, until a suspend to RAM. See Resetting the GPU in the README.
  void startPowerSaving() {
    startSocClockGating();
    if (base::commandLineOption(kGfxOffOption) == "0") {
      return;
    }
    if (keptPower_) {
      base::logWarning("Graphics clock gating, power gating and GFXOFF stay off until the GPU next "
                       "loses its power, since its engines were restarted with it kept.");
      return;
    }

    // The RLC gates the CP once it sees it idle, after which only a doorbell reaches it.
    base::logInfo("Moving the graphics ring to its doorbell.");
    base::logSync();
    gfx_->useDoorbell(doorbells_ + size_t{kGraphicsDoorbellIndex} * 4, kGraphicsDoorbellIndex);

    // amdgpu's late init turns clock gating on before it lets the engine power off.
    if (base::commandLineOption(kGfxCgOption) == "0") {
      base::logInfo("Graphics clock gating stays off (gfxcg=0).");
    } else {
      base::logInfo("Turning graphics clock gating on.");
      base::logSync();
      clockGating_ = gfx_->enableClockGating();
      if (clockGating_) {
        base::logInfo("Graphics clock gating is on: RLC_CGCG_CGLS_CTRL %08x, "
                      "RLC_CGTT_MGCG_OVERRIDE %08x, RLC_PG_CNTL %08x.",
                      read(kGcRlcCgcgCglsCtrl), read(kGcRlcCgttMgcgOverride), read(kGcRlcPgCntl));
      } else {
        base::logWarning("The RLC did not take graphics clock gating.");
      }
    }

    restoreGfxPowerGating();
    base::logInfo("Allowing GFXOFF.");
    base::logSync();
    if (gfxOff_) {
      gfxOff_->resume();
      return;
    }
    gfxOff_.emplace(executor_, mmio_);
    if (gfxOff_->start()) {
      mmio_.guardGraphics(&*gfxOff_);
    } else {
      gfxOff_.reset();
    }
  }

  // amdgpu's late init gates the bus interface, HDP and the memory hubs before the graphics engine.
  // Nothing outside the graphics core is involved, so unlike the graphics engine's gating this is
  // turned on again after a reset too.
  void startSocClockGating() {
    if (base::commandLineOption(kSocCgOption) == "0") {
      base::logInfo("Clock gating outside the engines stays as firmware set it (soccg=0).");
      return;
    }
    base::logInfo("Turning clock gating on in the bus interface, HDP and memory hubs.");
    base::logSync();
    socGating_.enable();
    base::logInfo("Clock gating is on outside the engines: %s; it found %s.",
                  SocClockGating::describe(socGating_.read()).c_str(),
                  SocClockGating::describe(*socGating_.ungated()).c_str());
  }

  // RLC_PG_CNTL's GFX_POWER_GATING_ENABLE, which GFXOFF needs and the SMU sets on SetGfxCGPG while
  // the RLC runs, as firmware has left it at bind. A suspend or a reset clears it before the RLC
  // stops (Graphics::disablePowerGating), and the message then goes while the RLC is stopped and
  // leaves it clear, as it did when sent again with the RLC running; GFXOFF then never switched the
  // engine off. So once the engines run again it is set as gfx_v9_0_enable_gfx_cg_power_gating sets
  // it.
  void restoreGfxPowerGating() {
    if (read(kGcRlcPgCntl) & kRlcPgGfxPowerGatingEnable) {
      return;
    }
    if (!gfx_->enablePowerGating()) {
      base::logWarning("Graphics power gating is off after a restart, and the RLC did not take "
                       "it (RLC_PG_CNTL %08x); GFXOFF will not switch the engine off.",
                       read(kGcRlcPgCntl));
    }
  }

  // The ring's pointers and the CP's, RLC's and GRBM's state, sampled twice 10 ms apart so a slow
  // ring can be told from a stopped one, then the GFXHUB's last fault.
  void reportGraphics(const Graphics &gfx) const {
    for (unsigned sample = 1; sample <= 2; ++sample) {
      base::logError("  Sample %u: read pointer %llx (written back %llx), write pointer %llx",
                     sample, static_cast<unsigned long long>(gfx.readPointer()),
                     static_cast<unsigned long long>(gfx.writtenBackReadPointer()),
                     static_cast<unsigned long long>(gfx.writePointer()));
      for (const auto *reg :
           {&kGrbmStatus, &kGrbmStatus2, &kGcGrbmStatusSe0, &kGcCpStat, &kGcCpBusyStat,
            &kGcCpCpfStatus, &kGcCpStalledStat1, &kGcCpStalledStat2, &kGcCpStalledStat3,
            &kGcCpPfpHeaderDump, &kGcCpMeHeaderDump, &kGcCpCeHeaderDump, &kGcCpPfpInstrPntr,
            &kGcCpMeInstrPntr, &kGcCpCeInstrPntr}) {
        dump(*reg);
      }
      usleep(10000);
    }
    for (const auto *reg :
         {&kCpMeCntl, &kCpMecCntl, &kRlcCntl, &kGcRlcStat, &kGcRlcSafeMode, &kGcRlcGpmStat,
          &kGcRlcGpmThreadEnable, &kGcRlcPgCntl, &kPwrMiscCntlStatus, &kGcScratchReg0}) {
      dump(*reg);
    }
    auto fault = gfxHub_->lastFault();
    base::logError("  GFXHUB fault status %08x at GPU %llx", fault.status,
                   static_cast<unsigned long long>(fault.address));
  }

  void reportSdma(const Sdma &sdma, const MemoryHub &hub) const {
    base::logError("  read pointer %llx (written back %llx), write pointer %llx",
                   static_cast<unsigned long long>(sdma.readPointer()),
                   static_cast<unsigned long long>(sdma.writtenBackReadPointer()),
                   static_cast<unsigned long long>(sdma.writePointer()));
    for (const auto *reg : {&kSdmaStatus, &kSdmaStatus1, &kSdmaF32Cntl, &kSdmaCntl, &kSdmaRbCntl,
                            &kGrbmStatus, &kGrbmStatus2}) {
      dump(*reg);
    }
    auto fault = hub.lastFault();
    base::logError("  MMHUB fault status %08x at GPU %llx", fault.status,
                   static_cast<unsigned long long>(fault.address));
  }

  // The first messages to the hardware: the SMU's firmware version, the interface it offers the
  // driver, and the graphics clock range, the queries amdgpu starts with. None changes the SMU's
  // state. Synced first, so a hang leaves the lines before it.
  void querySmu() {
    base::logInfo("Querying the SMU.");
    base::logSync();

    Smu smu(mmio_);
    auto version = smu.send(smu10::kGetSmuVersion);
    if (!version.ok()) {
      base::logError("The SMU did not answer GetSmuVersion: %s (%x).",
                     Smu::describe(version.response), version.response);
      return;
    }

    auto interface = smu.send(smu10::kGetDriverIfVersion);
    auto minimum = smu.send(smu10::kGetMinGfxclkFrequency);
    auto maximum = smu.send(smu10::kGetMaxGfxclkFrequency);
    for (const auto *answer : {&interface, &minimum, &maximum}) {
      if (!answer->ok()) {
        base::logError("The SMU answered a query with %s (%x).", Smu::describe(answer->response),
                       answer->response);
        return;
      }
    }

    base::logInfo("SMU firmware %u.%u.%u, driver interface %u; graphics clock %u-%u MHz.",
                  (version.value >> 24) & 0xff, (version.value >> 16) & 0xff,
                  (version.value >> 8) & 0xff, interface.value, minimum.value, maximum.value);
    smuVersion_ = version.value;
    minGraphicsClock_ = minimum.value;
    maxGraphicsClock_ = maximum.value;
  }

  // The PCI Express capability's supported link speed, as a generation, and width, or zeros if the
  // function has none.
  std::pair<uint32_t, uint32_t> pcieLink() const {
    constexpr size_t kStatus = 0x06;
    constexpr size_t kCapabilities = 0x34;
    constexpr uint16_t kHasCapabilities = 1u << 4;
    constexpr uint8_t kExpress = 0x10;
    constexpr size_t kLinkCapabilities = 0x0c;
    auto status = *reinterpret_cast<const volatile uint16_t *>(configuration_ + kStatus);
    if (!(status & kHasCapabilities)) {
      return {0, 0};
    }
    auto at = configuration_[kCapabilities] & 0xfcu;
    for (unsigned hops = 0; at && (hops < 48); ++hops) {
      if (configuration_[at] == kExpress) {
        auto link =
            *reinterpret_cast<const volatile uint32_t *>(configuration_ + at + kLinkCapabilities);
        return {link & 0xf, (link >> 4) & 0x3f};
      }
      at = configuration_[at + 1] & 0xfcu;
    }
    return {0, 0};
  }

  // What the device looks like to a client, from the hardware, the firmware and the SMU, as amdgpu
  // gathers it; see info.h. Empty if the shader layout's firmware is missing.
  std::optional<DeviceFacts> gatherFacts() {
    const auto &chip = variant();
    auto layoutFile = Firmware::read(chip.firmware, "gpu_info");
    auto layout = layoutFile.valid() ? ShaderLayout::parse(layoutFile) : std::nullopt;
    if (!layout) {
      base::logError(
          "Not serving clients: %s is not a usable shader layout (%s).", layoutFile.path().c_str(),
          layoutFile.valid() ? "its table is not understood" : layoutFile.error().c_str());
      return std::nullopt;
    }

    DeviceFacts facts;
    facts.device = device_;
    facts.pciRevision = pciRevision_;
    facts.chipRevision = strapRevision();
    // soc15_common_early_init.
    if (&chip == &kRaven2) {
      facts.externalRevision = facts.chipRevision + 0x79;
    } else if (device_ == 0x15d8) {
      facts.externalRevision = facts.chipRevision + 0x41;
    } else {
      facts.externalRevision = facts.chipRevision + ((facts.chipRevision == 1) ? 0x20 : 0x01);
    }
    facts.layout = *layout;
    readShaderHarvest(mmio_, facts);
    facts.gbAddrConfig = read(kGbAddrConfig);
    facts.minEngineClock = minGraphicsClock_ * 1000;
    facts.maxEngineClock = maxGraphicsClock_ * 1000;
    std::tie(facts.pcieGen, facts.pcieLanes) = pcieLink();

    // The versions amdgpu reports: each file's ucode version, and its feature version where its
    // header has one; the RLC's save/restore lists from rlc_firmware_header_v2_1; the SMU's
    // version as smu10_smumgr records it.
    auto version = [&](const char *name, size_t feature) -> FirmwareVersion {
      const auto *file = findFirmware(name);
      return file ? FirmwareVersion{file->version(), feature ? file->word(feature) : 0}
                  : FirmwareVersion{};
    };
    facts.firmware[AMDGPU_INFO_FW_GFX_ME] = version("me", kCpFeatureVersion);
    facts.firmware[AMDGPU_INFO_FW_GFX_PFP] = version("pfp", kCpFeatureVersion);
    facts.firmware[AMDGPU_INFO_FW_GFX_CE] = version("ce", kCpFeatureVersion);
    facts.firmware[AMDGPU_INFO_FW_GFX_MEC] = version("mec", kCpFeatureVersion);
    facts.mec2 = version("mec2", kCpFeatureVersion);
    facts.firmware[AMDGPU_INFO_FW_SDMA] = version("sdma", kSdmaFeatureVersion);
    facts.firmware[AMDGPU_INFO_FW_ASD] = version("asd", kPspFeatureVersion);
    const auto *rlc = findFirmware("rlc");
    if (!rlc) {
      rlc = findFirmware("rlc_am4");
    }
    if (rlc) {
      facts.firmware[AMDGPU_INFO_FW_GFX_RLC] = {rlc->version(), rlc->word(kRlcFeatureVersion)};
      facts.firmware[AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_CNTL] = {rlc->word(kRlcListCntlVersion),
                                                                  rlc->word(kRlcListCntlFeature)};
      facts.firmware[AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_GPM_MEM] = {rlc->word(kRlcListGpmVersion),
                                                                     rlc->word(kRlcListGpmFeature)};
      facts.firmware[AMDGPU_INFO_FW_GFX_RLC_RESTORE_LIST_SRM_MEM] = {rlc->word(kRlcListSrmVersion),
                                                                     rlc->word(kRlcListSrmFeature)};
    }
    facts.firmware[AMDGPU_INFO_FW_SMC] = {smuVersion_ >> 8, 0};
    // The video engine's, with no feature version, once it has passed its check.
    facts.video = videoSubmitters_[0].has_value();
    facts.videoEncode = videoSubmitters_[1].has_value();
    if (facts.video) {
      facts.firmware[AMDGPU_INFO_FW_VCN] = version("vcn", 0);
    }

    if (auto *file = fopen(kMarketingNames, "rb")) {
      std::string table;
      char chunk[4096];
      size_t got = 0;
      while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        table.append(chunk, got);
      }
      fclose(file);
      facts.marketingName = amdgpu::marketingName(table, device_, pciRevision_);
    }
    if (facts.marketingName.empty()) {
      facts.marketingName = "AMD Radeon Graphics";
    }
    return facts;
  }

  // Starts serving clients over the kernel rings the checks ran. False if the device cannot be
  // described.
  bool serve() {
    auto facts = gatherFacts();
    if (!facts) {
      return false;
    }
    info_.emplace(mmio_, std::move(*facts));
    const auto &described = info_->facts();
    base::logInfo("Serving %s (%s): %u CUs (%08x), render backends %x, PCIe gen %u x%u, %llu MB "
                  "of frame buffer heap, %s.",
                  described.marketingName.c_str(), variant().name, described.activeCus,
                  described.cuBitmap[0][0], described.enabledBackends, described.pcieGen,
                  described.pcieLanes, static_cast<unsigned long long>(heap_->size() >> 20),
                  !described.video        ? "without a video engine"
                  : described.videoEncode ? "with the video engine"
                                          : "with the video engine decoding alone");
    std::array<Submitter *, kTimelines> rings{};
    rings[kGraphicsTimeline] = &*gfxSubmitter_;
    rings[kComputeTimeline] = &*computeSubmitter_;
    for (unsigned index = 0; index < kVideoRings; ++index) {
      if (videoSubmitters_[index]) {
        rings[kVideoDecodeTimeline + index] = &*videoSubmitters_[index];
      }
    }
    auto limits = clientLimits(*heap_);
    base::logInfo("Each client's GPU context may take %llu MB of frame buffer memory, %llu MB kept "
                  "for the display's, and hold %llu MB of system memory.",
                  static_cast<unsigned long long>((heap_->size() - limits.vramReserve) >> 20),
                  static_cast<unsigned long long>(limits.vramReserve >> 20),
                  static_cast<unsigned long long>(limits.gtt >> 20));
    gpu_.reset(new Device{executor_, *info_, *gfxHub_, &*hub_, *heap_, gfxVmids_, limits, access_,
                          carveOutPages_, frameBuffer().physical, rings, display_.get()});
    server_ = std::make_unique<NativeServer>(*gpu_, name_);
    server_->onPowerReport([this] { return powerReport(); });
    server_->onPowerSample(
        [this](::Gpu::PowerSampleResults::Builder results) { powerSample(results); });

    // Last, since the checks above touch the engine's registers throughout, and from here every
    // access goes through the guard.
    startPowerSaving();

    computeSubmitter_->onWake([this] { return wakeCompute(); });
    computeSubmitter_->onIdle([this] { releaseGfxForCompute(); });

    // Watched only while something is outstanding, so an idle GPU does not wake the driver.
    for (auto *submitter : submitters()) {
      submitter->onSubmit([this] {
        if (!watchingSubmissions_) {
          watchingSubmissions_ = true;
          executor_.spawn(watchSubmissions());
        }
      });
    }

    callers_.gate().open(server_.get());
    return true;
  }

  // What firmware left: the chip, where its memory is, and whether its engines and the processors
  // it needs for power-up are running.
  // The Raven variant, which the strap revision tells apart from the device ID's.
  uint32_t strapRevision() const {
    return (read(kRccDev0Epf0Strap0) & kStrapRevisionMask) >> kStrapRevisionShift;
  }

  const Chip &variant() const { return (strapRevision() >= kRaven2Revision) ? kRaven2 : *chip_; }

  // The frame buffer's range in the GPU's own address space, and where it is in physical memory.
  // On an APU it is a carve-out of system memory the processor reaches directly.
  struct FrameBuffer {
    uint64_t gpu = 0;
    uint64_t physical = 0;
    uint64_t size = 0;
  };

  // Read once, at bind: firmware places the frame buffer, and the driver's every address in it
  // follows, so a suspend must not move it. Resume logs what the registers say after waking.
  FrameBuffer frameBuffer() const {
    if (!frameBuffer_) {
      frameBuffer_ = readFrameBuffer();
    }
    return *frameBuffer_;
  }

  FrameBuffer readFrameBuffer() const {
    FrameBuffer found;
    auto base = uint64_t{read(kMcVmFbLocationBase) & kFbLocationMask} << kFbLocationShift;
    auto top = uint64_t{read(kMcVmFbLocationTop) & kFbLocationMask} << kFbLocationShift;
    found.gpu = base;
    found.physical = uint64_t{read(kGcMcVmFbOffset)} << kFbLocationShift;
    found.size = (top >= base) ? top - base + (uint64_t{1} << kFbLocationShift) : 0;
    return found;
  }

  void report() const {
    base::logInfo("Took %s: %s (%04x, PCI revision %02x, strap revision %u), %llu KB of "
                  "registers.",
                  name_.c_str(), variant().name, device_, pciRevision_, strapRevision(),
                  static_cast<unsigned long long>(registerSize_ / 1024));

    auto memory = frameBuffer();
    auto megabytes = uint64_t{read(kRccConfigMemsize)};
    base::logInfo("Frame buffer: %llu MB at GPU %llx, physical %llx-%llx%s.",
                  static_cast<unsigned long long>(memory.size >> 20),
                  static_cast<unsigned long long>(memory.gpu),
                  static_cast<unsigned long long>(memory.physical),
                  static_cast<unsigned long long>(memory.physical + memory.size - 1),
                  (memory.size == (megabytes << 20)) ? "" : " (differs from RCC_CONFIG_MEMSIZE)");

    for (const auto *reg :
         {&kRccConfigMemsize, &kRccDev0Epf0Strap0, &kMcVmFbLocationBase, &kMcVmFbLocationTop,
          &kGcMcVmFbOffset, &kGbAddrConfig, &kGrbmStatus, &kGrbmStatus2, &kCpMeCntl, &kCpMecCntl,
          &kRlcCntl, &kMp0C2pMsg33, &kMp0C2pMsg81, &kMp1C2pMsg90}) {
      dump(*reg);
    }
  }

  base::Executor &executor_;
  std::string name_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  volatile uint8_t *configuration_ = nullptr;
  pci::Function pci_;
  base::Pageset registerPages_;
  base::Vmar registerMapping_;
  volatile uint8_t *registers_ = nullptr;
  size_t registerSize_ = 0;
  Mmio mmio_;
  std::optional<GfxOff> gfxOff_;
  bool watchingSubmissions_ = false;
  // By linux-firmware's name for each file, less the chip prefix: "sdma", "rlc" and so on.
  std::vector<std::pair<std::string, Firmware>> firmware_;
  base::Pageset carveOutPages_;
  base::Vmar carveOutMapping_;
  volatile uint8_t *carveOut_ = nullptr;
  std::optional<MemoryHub> hub_;
  std::optional<MemoryHub> gfxHub_;
  std::optional<Graphics> gfx_;
  std::optional<ComputeQueue> compute_;
  std::optional<CarveOutHeap> heap_;
  VmidPool gfxVmids_;
  std::unique_ptr<Context> context_;
  // The context's pages of system memory, which the translation check writes fences to.
  Buffer *systemBuffer_ = nullptr;
  std::optional<ComputeQueue> translated_;
  // Run the context's indirect buffers on the graphics ring and the VMID 0 compute queue.
  std::optional<Submitter> gfxSubmitter_;
  std::optional<Submitter> computeSubmitter_;
  std::optional<ComputeQueue> kiq_;
  volatile uint8_t *doorbells_ = nullptr;
  base::Pageset doorbellPages_;
  base::Vmar doorbellMapping_;
  // Where the driver's structures start in the carve-out; see kTmrSize.
  uint64_t work_ = 0;
  // SDMA, until its checks have passed; it is then powered down for good (sdmaPoweredDown_).
  std::optional<Sdma> sdma_;
  bool sdmaPoweredDown_ = false;
  // Where the PSP last loaded the video firmware, or zero if it did not.
  uint64_t vcnFirmware_ = 0;
  // The video engine, once its check has passed; powered down between uses.
  std::optional<Vcn> vcn_;
  // Run clients' work on its rings, decode then encode, once its check has passed.
  std::array<std::optional<Submitter>, kVideoRings> videoSubmitters_;
  // Whether it is powered up and started, when one of its rings was last used, whether the task
  // that powers it down once idle is running, and whether it is holding GFXOFF off.
  bool videoPowered_ = false;
  std::chrono::steady_clock::time_point videoLastUse_;
  bool watchingVideo_ = false;
  bool videoHoldsGfx_ = false;
  uint64_t videoWakes_ = 0;
  uint64_t videoSleeps_ = 0;
  std::optional<InterruptRing> ih_;
  // The kernel's record of the function, through which its message interrupt and system memory are
  // allocated.
  base::Device access_;
  base::Interrupt interrupt_;
  // Counted by the pump for the check.
  uint64_t interrupts_ = 0;
  uint64_t entries_ = 0;
  Counted sdmaTraps_;
  Counted endOfPipes_;
  Counted computeEndOfPipes_;
  Counted translatedEndOfPipes_;
  Counted flips_;
  Counted hotPlugs_;
  // The video engine's traps: the decode ring's, then each encode ring's.
  Counted vcnTraps_[1 + Vcn::kEncodeRings];
  Counted faults_;
  Counted rejected_;
  uint32_t smuVersion_ = 0;
  uint32_t minGraphicsClock_ = 0;
  uint32_t maxGraphicsClock_ = 0;
  // The automatic level's floors and ceilings, from bind on; see startClockLimits.
  std::optional<ClockLimits> clockLimits_;
  // What lighting a connector chooses the display's clocks among: the memory channels from the
  // video BIOS, and the SMU's levels once startClockLimits has read them, amdgpu's built-in ones
  // until then.
  ClockLevels clockLevels_;
  std::optional<DeviceInfo> info_;
  std::unique_ptr<Device> gpu_;
  std::unique_ptr<NativeServer> server_;
  struct {
    uint8_t client = 0;
    uint8_t vmid = 0;
    uint64_t address = 0;
    bool retry = false;
    bool write = false;
  } lastFault_;
  unsigned logged_ = 0;
  const Chip *chip_ = nullptr;
  uint16_t device_ = 0;
  uint8_t pciRevision_ = 0;
  std::unique_ptr<base::rpc::Client> managerTransport_;
  std::unique_ptr<rpc::DeviceManager::Client> manager_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
  Callers callers_{executor_, *this};
  std::unique_ptr<Presenter> presenter_;
  std::optional<Backlight> backlight_;
  std::unique_ptr<PanelOutput> panelOutput_;
  // The video BIOS's display paths, and the connectors besides the panel's, which the display
  // refers to and so outlive it.
  std::vector<DisplayPath> displayPaths_;
  std::optional<Connectors> connectors_;
  std::unique_ptr<AmdDisplay> display_;
  // The video BIOS, which the panel and the pipes lighting the connectors run tables from.
  std::optional<VideoBios> bios_;
  // What lights the panel again after a suspend, or why there is nothing that can.
  std::unique_ptr<Panel> panel_;
  // What lights the connectors' displays, once startLighting has what it needs.
  std::unique_ptr<PipeLighting> lighting_;
  std::string panelWhy_ = "the video BIOS has not been read yet";
  // Held while the panel is switched off or on, and by suspending, waking and resetting, which
  // switch it themselves; and whether blanking switched it off, which waking or a reset undoes.
  base::AsyncMutex panelPower_{executor_};
  bool panelOff_ = false;
  // How far bring-up got, which resume repeats.
  bool pspStarted_ = false;
  bool computePolling_ = false;
  // Whether graphics clock gating is on, which a suspend or reset turns off.
  bool clockGating_ = false;
  // The clock gating outside the engines, which startPowerSaving turns on and a suspend or reset
  // turns off.
  SocClockGating socGating_{mmio_};
  bool suspended_ = false;
  // Whether the engines were last started again with the power kept, by a reset or
  // amdgpucycle=1, which keeps power saving off until a suspend to RAM (startPowerSaving).
  bool keptPower_ = false;
  // A reset asked for or under way, which a suspend waits for; when the last few were and whose
  // program each was blamed on, empty if none, for the limits; and how many there have been.
  bool resetAsked_ = false;
  bool resetting_ = false;
  base::Waiters resetDone_{executor_};
  struct Reset {
    std::chrono::steady_clock::time_point at;
    std::string application;
  };
  std::vector<Reset> resets_;
  uint64_t resetCount_ = 0;
  // How many hung rings killing a context's waves let go on, without a reset.
  uint64_t wavesKilled_ = 0;
  // How many times the compute queue was found lost to GFXOFF and started again.
  uint64_t computeRestarts_ = 0;
  // Whether GFXOFF is held off for submissions pending on the compute queue.
  bool computeHoldsGfx_ = false;
  // Whether waves were killed on the compute queue since it last started.
  bool computeWavesKilled_ = false;
  // The function's message interrupt, which waking clears from its MSI-X table.
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;
  mutable std::optional<FrameBuffer> frameBuffer_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Driver &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::amdgpu

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::amdgpu::Driver driver(executor);
  desktop::amdgpu::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
