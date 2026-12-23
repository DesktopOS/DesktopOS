/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU native contexts
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"
#include "../gpuservice/vdrm.h"
#include "context.h"
#include "info.h"
#include "protocol.h"
#include "submitter.h"

#include <array>
#include <base/async.h>
#include <base/pageset.h>
#include <base/process.h>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::amdgpu {

class AmdDisplay;

// What every client's context shares: besides what the service shares with them (the executor, and
// whether the device can be reached), the device's description, the memory contexts are made from,
// the kernel rings that run their work, and the display they present to.
struct Device : gpuservice::Device {
  const DeviceInfo &info;
  MemoryHub &hub;
  // The MMHUB, which contexts are enabled on too, for the video engine.
  MemoryHub *videoHub;
  CarveOutHeap &heap;
  VmidPool &vmids;
  // What the context of a client that does not open the display may allocate; a display client's
  // may also take the frame buffer memory kept for them (vramReserve), since what it presents must
  // be there.
  Context::Limits limits;
  // The device handle GTT buffers are allocated through.
  base::DeviceRef access;
  // The carve-out and where it starts in physical memory: a VRAM buffer lent to a client is a view
  // of its part of this.
  const base::Pageset &carveOut;
  uint64_t carveOutBase;
  // By timeline: the graphics ring at kGraphicsTimeline, the compute queue at kComputeTimeline,
  // and the video engine's rings from kVideoDecodeTimeline if it serves clients; null elsewhere.
  std::array<Submitter *, kTimelines> rings{};
  // What the display shows on each output. A buffer leaves every screen before its memory is
  // freed.
  AmdDisplay *display = nullptr;
};

// One client's side of Mesa's amdgpu native-context protocol, as virglrenderer's amdgpu renderer
// (amdgpu_renderer.c) serves it for a virtual machine: the client's commands, carried by
// GpuContext.submit, run against its own GPU address space (a Context), and each command's answer
// goes to the response memory the client maps, the blob with ID 0, framed as VdrmContext frames
// them. See drivers/gpu.md.
//
// Buffers a GEM_NEW makes wait, under the client's blob ID, for createBlob to claim them, which
// gives each the resource ID later commands name it by. A command the protocol cannot carry out
// stops the rest of its submission, as it does in virglrenderer; one that fails in the way the
// amdgpu kernel interface fails reports the error in its answer.
class NativeContext : public gpuservice::VdrmContext {
public:
  // A context within the device's limits, charging its system memory to `payer`. One of the
  // display's clients', if `display`, may take the frame buffer memory kept for them, and keeps a
  // VMID of its own. Null, with `reason` set, if the device has no memory for another context, or
  // no VMID it could keep.
  static std::unique_ptr<NativeContext> create(Device &device, bool display, Payer payer,
                                               const char *&reason);
  ~NativeContext() override;

  NativeContext(const NativeContext &) = delete;
  NativeContext &operator=(const NativeContext &) = delete;

  Context &vm() { return *context_; }
  const Context &vm() const { return *context_; }
  const gpuservice::Progress &progress() const override { return *context_; }

  // Where the context runs, for the log: "in VMID 3", or "sharing the VMIDs".
  std::string describe() const override;

  // The response memory, `size` bytes the client maps, laid out as amdvgpu_shmem followed by the
  // space answers are written to. Null if there is already one, the size is out of range or there
  // is no memory.
  const base::Pageset *createResponses(uint64_t size) override;

  // Runs the commands in `bytes`, submitted on `timeline`. A submission on a ring's timeline must
  // hold one CS_SUBMIT for that ring, whose sequence is returned; one on timeline zero, commands
  // the driver finishes before answering, returns that timeline's next sequence, already complete.
  // Empty if a command could not be carried out; those before it have taken effect.
  base::Async<std::optional<uint32_t>> execute(std::span<const uint8_t> bytes,
                                               uint32_t timeline) override;

  // What BO_QUERY_INFO reports of a buffer: GEM_NEW's request, and what SET_METADATA gave since.
  struct Description {
    uint64_t allocSize = 0;
    uint64_t alignment = 0;
    uint32_t preferredHeap = 0;
    uint64_t flags = 0;
    uint64_t metadataFlags = 0;
    uint64_t tilingInfo = 0;
    uint32_t metadataSize = 0;
    uint32_t metadata[64] = {};
  };

  // A buffer GEM_NEW made and createBlob has claimed, or another context's buffer attached here.
  struct Object : gpuservice::BackendObject, Description {
    uint64_t size() const override { return buffer->size(); }
    uint32_t blobId = 0;
    // What its mappings are made as (Context::map's owner), which no other object of the context
    // ever has, while a resource ID may be another's once this is released.
    uint32_t mapper = 0;
    Buffer *buffer = nullptr;
    // The client's mapping of frame buffer memory, which is revoked when the object goes.
    base::Pageset view;
  };

  // A buffer apart from any context, described as it was when its memory was asked for.
  struct Memory : gpuservice::BackendMemory, Description {
    std::shared_ptr<Buffer> buffer;
  };

  // Makes the buffer GEM_NEW made under `blobId` the resource `resourceId`. Null if there is none,
  // or it is smaller than `size`.
  Object *claim(uint64_t blobId, uint64_t size, uint32_t resourceId) override;

  // `object`'s memory, which is freed once every context has released it and this is let go. It
  // stops counting against this context's limits once this context releases it.
  std::shared_ptr<gpuservice::BackendMemory>
  memory(const gpuservice::BackendObject &object) override;

  // Makes `memory` the resource `resourceId` of this context, so commands here can map it and name
  // it, as amdgpu_bo_import makes a dma-buf a buffer of another process's address space. It reports
  // what the GEM_NEW and SET_METADATA of the context that gave it said. The client cannot map it.
  Object *attach(const std::shared_ptr<gpuservice::BackendMemory> &memory,
                 uint32_t resourceId) override;

  // The client's view of `object`'s memory, which it maps with `cache`: frame buffer memory
  // write-combining through a physical view, and system memory through its own pages, write-back
  // even when the client asked for write-combining (AMDGPU_GEM_CREATE_CPU_GTT_USWC). Null if there
  // is no memory for the view.
  const base::Pageset *view(gpuservice::BackendObject &object, MemoryCache &cache) override;

  // Frees the resource once the GPU is done with it: its mappings go at once, then their entries
  // and the memory once every submission the context has made so far has completed. The client's
  // view is revoked.
  void release(uint32_t resourceId) override;

  // Waits for every submission so far to complete, then frees every resource. Nothing may be
  // submitted after it starts. Always true.
  base::Async<bool> close() override;

  // A GPUVM fault in this context's address space, through `hub` (kGfxhubNumber or kMmhubNumber):
  // reported to AMDGPU_INFO_GPUVM_FAULT, and the context is lost, as the client learns from the
  // response memory's async_error and the progress page.
  void fault(uint64_t address, uint32_t status, uint32_t hub);

  // Marks the context lost.
  void lose() override;

protected:
  uint32_t requestSize(uint32_t command) const override;
  base::Async<int> runCommand(const gpuservice::VdrmRequest &header, const uint8_t *command,
                              uint32_t timeline, std::optional<uint32_t> &submitted) override;
  const std::string &owner() const override { return context_->owner(); }

private:
  explicit NativeContext(Device &device) : device_(device) {}

  // Whose work the context's is, for the log.
  const char *who() const;

  // The response memory's shared header, or null if there is none.
  amdvgpu_shmem *shared() const { return reinterpret_cast<amdvgpu_shmem *>(sharedHeader()); }
  void reportAsyncError();
  void updateHeaps();
  // The heaps as the client is told of them: the frame buffer memory it may take and how much of
  // that anyone holds, as amdgpu reports the device's VRAM, since contexts share it; and its own
  // system memory, which it alone is limited in.
  MemoryReport memory() const;
  // Logs why a GEM_NEW of `size` bytes in `domains` found no memory, which the client learns only
  // as ENOMEM.
  void logRefusal(uint64_t size, uint32_t domains) const;
  base::Async<bool> waitForIssued(std::array<uint32_t, kTimelines> issued);

  // Each returns zero, or a negative errno that stops the submission.
  int queryInfo(const uint8_t *command);
  int gemNew(const uint8_t *command);
  int bufferVaOp(const uint8_t *command);
  base::Async<int> submit(const uint8_t *command, uint32_t length, uint32_t timeline,
                          uint32_t &sequence);
  int setMetadata(const uint8_t *command, uint32_t length);
  int bufferQueryInfo(const uint8_t *command);
  int createContext(const uint8_t *command);
  int reserveVmid(const uint8_t *command);
  int setPstate(const uint8_t *command);
  int queryFenceStatus(const uint8_t *command);

  Object *object(uint32_t resourceId);
  // Where the processor writes the user fence `fence` names, or null if it is not an aligned 64-bit
  // word within a buffer of this context.
  volatile uint8_t *fenceAt(const drm_amdgpu_cs_chunk_fence &fence);
  // Revokes the client's view of the object's memory and frees it. The GPU must be done with it.
  void free(Object &object);

  // The last changes to the address space, which a fault report searches for what was at the
  // faulting address.
  enum class Change : uint8_t { kMapped, kMapRefused, kUnmapped, kUnmapRefused, kReleased };
  struct Remembered {
    std::chrono::steady_clock::time_point when;
    Change change;
    // Whether submissions were in flight, so the entries outlived the change.
    bool inFlight;
    uint32_t resourceId;
    uint64_t address;
    uint64_t size;
  };
  static constexpr size_t kRemembered = 256;
  void remember(Change change, uint32_t resourceId, uint64_t address, uint64_t size);
  // Logs what the address space knows of `address`, and the changes that touched it.
  void reportFault(uint64_t address) const;

  Device &device_;
  std::unique_ptr<Context> context_;

  // GEM_NEW's buffers by blob ID until claimed, then by resource ID.
  std::map<uint32_t, std::unique_ptr<Object>> unclaimed_;
  std::map<uint32_t, std::unique_ptr<Object>> objects_;
  uint32_t nextMapper_ = 1;
  // Objects released but not yet freed.
  size_t freeing_ = 0;

  // CREATE_CTX's contexts. They share the client's timelines: amdgpu_virtio numbers a context's
  // submissions per ring, and uses one context unless told otherwise.
  std::vector<uint32_t> contexts_;
  uint32_t nextContextId_ = 1;

  std::array<Remembered, kRemembered> remembered_{};
  size_t changes_ = 0;

  FaultReport fault_;
  bool lost_ = false;
  bool closing_ = false;
};
} // namespace desktop::amdgpu
