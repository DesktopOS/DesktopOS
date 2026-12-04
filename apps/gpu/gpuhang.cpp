/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Hangs the GPU on purpose
 *   Desktop Applications
 **********************************************************/
#include <amdgpu/protocol.h>
#include <atomic>
#include <base/process.h>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <drm-uapi/xe_drm.h>
#include <gpu/native.h>
#include <gpu/xe_native.h>
#include <initializer_list>
#include <span>
#include <stdio.h>
#include <string_view>
#include <thread>
#include <vector>

// Hangs the AMD or Intel GPU in one of the ways a program can, then checks that the driver
// recovered it: the context that hung it is lost, and a new context's work runs on two engines (the
// AMD GPU's graphics ring and compute queue; the Intel GPU's rcs0, on its primary GT, and vcs0, on
// its media GT). See Resetting the GPU in drivers/amdgpu/README.md and Hangs in
// drivers/intelgpu/README.md. Exits with 0 once the GPU is back, 1 if it is not, and 2 where no GPU
// speaks either driver's protocol, as under QEMU.

namespace desktop {
namespace {

using Clock = std::chrono::steady_clock;

// amdgpu_virtio's timelines for the graphics ring and the compute queue.
constexpr uint32_t kGraphics = 1;
constexpr uint32_t kCompute = 2;

constexpr uint64_t kResponseSize = 64 * 1024;
constexpr uint64_t kBufferSize = 64 * 1024;
// Where the program maps its one buffer, which is system memory. Nothing is mapped at
// kUnmappedAddress.
constexpr uint64_t kBufferAddress = 0x200000000;
constexpr uint64_t kUnmappedAddress = 0x300000000;

// Where things are in the buffer: the indirect buffers, the shader (aligned to 256 bytes, as
// COMPUTE_PGM_LO addresses it), the dword a wait polls, which stays zero, and the values the check
// afterwards writes.
constexpr uint32_t kGraphicsIndirect = 0x0;
constexpr uint32_t kComputeIndirect = 0x400;
constexpr uint32_t kShader = 0x1000;
constexpr uint32_t kPolled = 0x2000;
constexpr uint32_t kGraphicsValue = 0x2100;
constexpr uint32_t kComputeValue = 0x2104;

// PM4 type-3 packets, as gfx_v9_0.c and Mesa build them. The shader type bit marks a packet that
// sets or starts compute shader state, as libdrm's dispatch tests mark theirs.
uint32_t packet3(uint32_t opcode, uint32_t count, bool compute = false) {
  return (3u << 30) | ((count & 0x3fff) << 16) | (opcode << 8) | (compute ? 2u : 0u);
}
constexpr uint32_t kOpDispatchDirect = 0x15;
constexpr uint32_t kOpWriteData = 0x37;
constexpr uint32_t kOpWaitRegMem = 0x3c;
constexpr uint32_t kOpSetShReg = 0x76;
constexpr uint32_t kNop = 0xffff1000;
// WRITE_DATA to memory, confirmed.
constexpr uint32_t kWriteMemoryConfirmed = (5u << 8) | (1u << 20);
// WAIT_REG_MEM on memory until it equals the reference, polled by the ME.
constexpr uint32_t kWaitMemoryEqual = 3u | (1u << 4);

// GFX 9's compute registers as SET_SH_REG names them, from the SH block at 0x2c00
// (gc_9_1_offset.h), and the values libdrm's dispatch tests give a one-wave shader.
constexpr uint32_t kComputeStartX = 0x2e04 - 0x2c00;
constexpr uint32_t kComputeNumThreadX = 0x2e07 - 0x2c00;
constexpr uint32_t kComputePgmLo = 0x2e0c - 0x2c00;
constexpr uint32_t kComputePgmRsrc1 = 0x2e12 - 0x2c00;
constexpr uint32_t kComputeResourceLimits = 0x2e15 - 0x2c00;
constexpr uint32_t kComputeStaticThreadMgmtSe0 = 0x2e16 - 0x2c00;
constexpr uint32_t kComputeTmpringSize = 0x2e18 - 0x2c00;
// Eight VGPRs and sixteen SGPRs, IEEE float mode.
constexpr uint32_t kShaderRsrc1 = 0x000c0041;
// DISPATCH_INITIATOR's COMPUTE_SHADER_EN.
constexpr uint32_t kDispatchInitiator = 1;
// s_branch -1: a branch to itself.
constexpr uint32_t kLoopForever = 0xbf82ffff;

// The ways to hang each GPU.
enum class Hang { kWait, kFault, kShader, kLoop, kSpin, kXeFault };
struct Way {
  const char *name;
  Hang hang;
  uint32_t timeline;
  const char *description;
};
constexpr Way kAmdWays[] = {
    {"wait", Hang::kWait, kGraphics,
     "the graphics ring waits for a value in memory that never comes"},
    {"fault", Hang::kFault, kCompute,
     "the compute queue writes to an unmapped address, which stops its MEC"},
    {"shader", Hang::kShader, kCompute, "the compute queue runs a shader that never ends"},
};
constexpr Way kIntelWays[] = {
    {"loop", Hang::kLoop, 0,
     "rcs0 runs a batch that jumps to itself, letting other contexts in, until the driver's job "
     "timeout takes it off"},
    {"spin", Hang::kSpin, 0,
     "rcs0 runs a batch that jumps to itself and cannot be preempted, which the GuC resets the "
     "engine to stop"},
    {"fault", Hang::kXeFault, 0, "rcs0 writes to an address its VM does not map"},
};

long long millisecondsSince(Clock::time_point start) {
  return static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
}

// One client of the native-context protocol, as amdgpu_virtio drives it: commands with a sequence
// number and a place in the response memory, submitted through libgpu, and one buffer of system
// memory mapped in its address space.
class Client {
public:
  explicit Client(desktop_gpu *gpu, const char *name, uint32_t timelines)
      : context_(desktop_gpu_context_create(gpu, name, timelines)) {}

  ~Client() {
    desktop_gpu_resource_destroy(buffer_);
    desktop_gpu_resource_destroy(responses_);
    desktop_gpu_context_destroy(context_);
  }

  Client(const Client &) = delete;
  Client &operator=(const Client &) = delete;

  // The response memory, an amdgpu context, and the buffer made, claimed and mapped. False if any
  // failed, with `failed` saying which.
  bool start(const char *&failed) {
    if (!context_) {
      failed = "no GPU context";
      return false;
    }
    responses_ = desktop_gpu_resource_create(context_, VIRTGPU_BLOB_MEM_HOST3D,
                                             VIRTGPU_BLOB_FLAG_USE_MAPPABLE, 0, kResponseSize);
    size_t size = 0;
    shared_ =
        responses_
            ? static_cast<amdvgpu_shmem *>(desktop_gpu_resource_map(responses_, nullptr, &size))
            : nullptr;
    if (!shared_ || (size != kResponseSize)) {
      failed = "no response memory";
      return false;
    }

    amdgpu_ccmd_create_ctx_req create{};
    create.hdr.cmd = AMDGPU_CCMD_CREATE_CTX;
    auto *created = reinterpret_cast<amdgpu_ccmd_create_ctx_rsp *>(
        answer(create.hdr, sizeof(amdgpu_ccmd_create_ctx_rsp)));
    if (!send(create.hdr, sizeof(create)) || created->hdr.ret || !created->ctx_id) {
      failed = "CREATE_CTX failed";
      return false;
    }
    amdgpuContext_ = created->ctx_id;

    constexpr uint32_t kBlobId = 1;
    amdgpu_ccmd_gem_new_req made{};
    made.hdr.cmd = AMDGPU_CCMD_GEM_NEW;
    made.blob_id = kBlobId;
    made.r.alloc_size = kBufferSize;
    made.r.phys_alignment = 4096;
    made.r.preferred_heap = AMDGPU_GEM_DOMAIN_GTT;
    made.r.flags = AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;
    buffer_ =
        send(made.hdr, sizeof(made))
            ? desktop_gpu_resource_create(context_, VIRTGPU_BLOB_MEM_HOST3D,
                                          VIRTGPU_BLOB_FLAG_USE_MAPPABLE, kBlobId, kBufferSize)
            : nullptr;
    size_t mapped = 0;
    cpu_ =
        buffer_
            ? static_cast<volatile uint8_t *>(desktop_gpu_resource_map(buffer_, nullptr, &mapped))
            : nullptr;
    if (!cpu_ || (mapped != kBufferSize)) {
      failed = "GEM_NEW and createBlob did not make a buffer";
      return false;
    }

    amdgpu_ccmd_bo_va_op_req map{};
    map.hdr.cmd = AMDGPU_CCMD_BO_VA_OP;
    map.va = kBufferAddress;
    map.vm_map_size = kBufferSize;
    map.flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE;
    map.res_id = desktop_gpu_resource_command_id(buffer_);
    map.op = AMDGPU_VA_OP_MAP;
    auto *mappedAnswer =
        reinterpret_cast<amdgpu_ccmd_rsp *>(answer(map.hdr, sizeof(amdgpu_ccmd_rsp)));
    if (!send(map.hdr, sizeof(map)) || mappedAnswer->ret) {
      failed = "BO_VA_OP could not map the buffer";
      return false;
    }
    return true;
  }

  volatile uint32_t &dword(uint32_t offset) {
    return *reinterpret_cast<volatile uint32_t *>(cpu_ + offset);
  }

  // Writes `dwords` at `offset` in the buffer, padded with NOPs to a multiple of 8, and returns
  // how many it wrote.
  uint32_t write(uint32_t offset, const std::vector<uint32_t> &dwords) {
    uint32_t count = 0;
    for (auto value : dwords) {
      dword(offset + 4 * count++) = value;
    }
    while (count % 8) {
      dword(offset + 4 * count++) = kNop;
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return count;
  }

  // A CS_SUBMIT of the indirect buffer at `offset` on `timeline`, as amdgpu_virtio lays one out,
  // with the buffer as its list and no user fence. False if the driver refused it.
  bool submit(uint32_t timeline, uint32_t offset, uint32_t dwords) {
    struct Descriptor {
      uint16_t chunk;
      uint16_t dwords;
      uint32_t offset;
    };
    drm_amdgpu_cs_chunk_ib ib{};
    ib.va_start = kBufferAddress + offset;
    ib.ib_bytes = dwords * 4;
    ib.ip_type = (timeline == kGraphics) ? AMDGPU_HW_IP_GFX : AMDGPU_HW_IP_COMPUTE;
    drm_amdgpu_bo_list_entry list{desktop_gpu_resource_command_id(buffer_), 0};

    std::vector<uint8_t> bytes(sizeof(amdgpu_ccmd_cs_submit_req) + 2 * sizeof(Descriptor));
    Descriptor descriptors[2] = {
        {AMDGPU_CHUNK_ID_IB, sizeof(ib) / 4, 0},
        {AMDGPU_CHUNK_ID_BO_HANDLES, sizeof(list) / 4, sizeof(ib)},
    };
    memcpy(bytes.data() + sizeof(amdgpu_ccmd_cs_submit_req), descriptors, sizeof(descriptors));
    auto *ibBytes = reinterpret_cast<const uint8_t *>(&ib);
    bytes.insert(bytes.end(), ibBytes, ibBytes + sizeof(ib));
    auto *listBytes = reinterpret_cast<const uint8_t *>(&list);
    bytes.insert(bytes.end(), listBytes, listBytes + sizeof(list));
    bytes.resize((bytes.size() + 7) & ~size_t{7});

    auto &request = *reinterpret_cast<amdgpu_ccmd_cs_submit_req *>(bytes.data());
    request.hdr.cmd = AMDGPU_CCMD_CS_SUBMIT;
    request.ctx_id = amdgpuContext_;
    request.num_chunks = 2;
    request.ring_idx = timeline;
    answer(request.hdr, sizeof(amdgpu_ccmd_rsp));
    return send(request.hdr, static_cast<uint32_t>(bytes.size()), timeline);
  }

  // Waits up to `limit` for the last submission to complete. 1 if it did, -1 if the context was
  // lost, 0 if neither happened in time.
  int wait(uint32_t timeline, std::chrono::milliseconds limit) {
    auto start = Clock::now();
    for (;;) {
      auto generation = desktop_gpu_progress_generation(context_);
      auto done = desktop_gpu_completed(context_, timeline, completion_);
      if (done) {
        return (done > 0) ? 1 : -1;
      }
      auto left =
          limit - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
      if (left.count() <= 0) {
        return 0;
      }
      desktop_gpu_wait_progress(context_, generation,
                                static_cast<uint64_t>(left.count()) * 1'000'000);
    }
  }

private:
  // Room for an answer of `size` bytes, its header filled in as vdrm_alloc_rsp does.
  uint8_t *answer(vdrm_ccmd_req &request, uint32_t size) {
    size = (size + 7) & ~7u;
    auto *memory = reinterpret_cast<uint8_t *>(shared_) + shared_->base.rsp_mem_offset;
    if (next_ + size > kResponseSize - shared_->base.rsp_mem_offset) {
      next_ = 0;
    }
    request.rsp_off = next_;
    next_ += size;
    memset(memory + request.rsp_off, 0, size);
    reinterpret_cast<vdrm_ccmd_rsp *>(memory + request.rsp_off)->len = size;
    return memory + request.rsp_off;
  }

  // Sends `request`, `length` bytes, on `timeline`. False if the driver refused it.
  bool send(vdrm_ccmd_req &request, uint32_t length, uint32_t timeline = 0) {
    request.len = length;
    request.seqno = ++seqno_;
    if (desktop_gpu_submit(context_, &request, length, timeline, nullptr, 0, &completion_)) {
      return false;
    }
    return __atomic_load_n(&shared_->base.seqno, __ATOMIC_ACQUIRE) == seqno_;
  }

  desktop_gpu_context *context_;
  desktop_gpu_resource *responses_ = nullptr;
  amdvgpu_shmem *shared_ = nullptr;
  desktop_gpu_resource *buffer_ = nullptr;
  volatile uint8_t *cpu_ = nullptr;
  uint32_t amdgpuContext_ = 0;
  uint32_t next_ = 0;
  uint32_t seqno_ = 0;
  uint64_t completion_ = 0;
};

// The indirect buffer that hangs the GPU `way`'s way, written at `offset`. Returns its length.
uint32_t writeHang(Client &client, const Way &way, uint32_t offset) {
  switch (way.hang) {
  case Hang::kWait:
    client.dword(kPolled) = 0;
    return client.write(offset, {packet3(kOpWaitRegMem, 5), kWaitMemoryEqual,
                                 static_cast<uint32_t>(kBufferAddress + kPolled),
                                 static_cast<uint32_t>((kBufferAddress + kPolled) >> 32), 1,
                                 0xffffffff, 4});
  case Hang::kFault:
    return client.write(offset, {packet3(kOpWriteData, 3), kWriteMemoryConfirmed,
                                 static_cast<uint32_t>(kUnmappedAddress),
                                 static_cast<uint32_t>(kUnmappedAddress >> 32), 0x6a6a6a6a});
  case Hang::kShader: {
    client.write(kShader, {kLoopForever});
    auto shader = kBufferAddress + kShader;
    std::vector<uint32_t> dwords;
    auto set = [&dwords](uint32_t reg, std::initializer_list<uint32_t> values) {
      dwords.push_back(packet3(kOpSetShReg, static_cast<uint32_t>(values.size()), true));
      dwords.push_back(reg);
      dwords.insert(dwords.end(), values);
    };
    set(kComputeStartX, {0, 0, 0});
    set(kComputeTmpringSize, {0});
    set(kComputeStaticThreadMgmtSe0, {0xffffffff, 0xffffffff});
    set(kComputePgmLo, {static_cast<uint32_t>(shader >> 8), static_cast<uint32_t>(shader >> 40)});
    set(kComputePgmRsrc1, {kShaderRsrc1, 0});
    set(kComputeNumThreadX, {64, 1, 1});
    set(kComputeResourceLimits, {0});
    dwords.insert(dwords.end(), {packet3(kOpDispatchDirect, 3, true), 1, 1, 1, kDispatchInitiator});
    return client.write(offset, dwords);
  }
  default:
    return 0;
  }
}

// A WRITE_DATA of `value` to the buffer at `target`, on `timeline`. True if it completed within a
// second and the value landed.
bool writes(Client &client, uint32_t timeline, uint32_t offset, uint32_t target, uint32_t value) {
  client.dword(target) = 0;
  auto dwords =
      client.write(offset, {packet3(kOpWriteData, 3), kWriteMemoryConfirmed,
                            static_cast<uint32_t>(kBufferAddress + target),
                            static_cast<uint32_t>((kBufferAddress + target) >> 32), value});
  return client.submit(timeline, offset, dwords) &&
         (client.wait(timeline, std::chrono::seconds(1)) > 0) && (client.dword(target) == value);
}

// Where the Intel client maps its one buffer, whose layout is: the batch that hangs, each engine's
// check batch, and the values the checks store.
constexpr uint32_t kXeHangBatch = 0x0;
constexpr uint32_t kXeRenderBatch = 0x400;
constexpr uint32_t kXeVideoBatch = 0x800;
constexpr uint32_t kXeRenderValue = 0x2000;
constexpr uint32_t kXeVideoValue = 0x2004;

// MI commands, as xe's instructions/xe_mi_commands.h builds them; addresses are in the VM.
constexpr uint32_t mi(uint32_t opcode, uint32_t length = 0) { return (opcode << 23) | length; }
constexpr uint32_t kMiNoop = mi(0x00);
constexpr uint32_t kMiArbCheck = mi(0x05);
constexpr uint32_t kMiBatchBufferEnd = mi(0x0a);
// MI_STORE_DATA_IMM of one dword, and MI_BATCH_BUFFER_START to a PPGTT address.
constexpr uint32_t kMiStoreDataImm = mi(0x20, 2);
constexpr uint32_t kMiBatchBufferStart = mi(0x31, 1) | (1u << 8);
// The PAT index the driver's own check binds with: write-back, snooped.
constexpr uint16_t kXePat = 1;

// One client of the xe native context, as Mesa's Intel virtio layer drives it: commands framed as
// vdrm frames them, one VM without scratch pages, so a stray address faults, and one buffer of
// system memory bound in it.
class XeClient {
public:
  explicit XeClient(desktop_gpu *gpu, const char *name, uint32_t timelines)
      : context_(desktop_gpu_context_create(gpu, name, timelines)) {}

  ~XeClient() {
    desktop_gpu_resource_destroy(buffer_);
    desktop_gpu_resource_destroy(responses_);
    desktop_gpu_context_destroy(context_);
  }

  XeClient(const XeClient &) = delete;
  XeClient &operator=(const XeClient &) = delete;

  // The response memory, the VM, and the buffer made, mapped and bound. False if any failed, with
  // `failed` saying which.
  bool start(const char *&failed) {
    if (!context_) {
      failed = "no GPU context";
      return false;
    }
    responses_ = desktop_gpu_resource_create(context_, VIRTGPU_BLOB_MEM_HOST3D,
                                             VIRTGPU_BLOB_FLAG_USE_MAPPABLE, 0, kResponseSize);
    size_t size = 0;
    shared_ =
        responses_
            ? static_cast<desktop_xe_shared *>(desktop_gpu_resource_map(responses_, nullptr, &size))
            : nullptr;
    if (!shared_ || (size != kResponseSize)) {
      failed = "no response memory";
      return false;
    }

    desktop_xe_vm_create create{};
    create.hdr.cmd = DESKTOP_XE_VM_CREATE;
    auto *created = reinterpret_cast<desktop_xe_vm_create_response *>(
        answer(create.hdr, sizeof(desktop_xe_vm_create_response)));
    if (!send(create.hdr, sizeof(create)) || created->ret || !created->vm_id) {
      failed = "VM_CREATE failed";
      return false;
    }
    vm_ = created->vm_id;

    constexpr uint32_t kBlobId = 1;
    desktop_xe_gem_create made{};
    made.hdr.cmd = DESKTOP_XE_GEM_CREATE;
    made.size = kBufferSize;
    made.placement = 1;
    made.blob_id = kBlobId;
    made.cpu_caching = DRM_XE_GEM_CPU_CACHING_WB;
    auto *madeAnswer = reinterpret_cast<desktop_xe_gem_create_response *>(
        answer(made.hdr, sizeof(desktop_xe_gem_create_response)));
    buffer_ =
        (send(made.hdr, sizeof(made)) && !madeAnswer->ret)
            ? desktop_gpu_resource_create(context_, VIRTGPU_BLOB_MEM_HOST3D,
                                          VIRTGPU_BLOB_FLAG_USE_MAPPABLE, kBlobId, kBufferSize)
            : nullptr;
    size_t mapped = 0;
    cpu_ =
        buffer_
            ? static_cast<volatile uint8_t *>(desktop_gpu_resource_map(buffer_, nullptr, &mapped))
            : nullptr;
    if (!cpu_ || (mapped != kBufferSize)) {
      failed = "GEM_CREATE and createBlob did not make a buffer";
      return false;
    }

    std::vector<uint8_t> bytes(sizeof(desktop_xe_vm_bind) + sizeof(desktop_xe_bind_op));
    auto &bind = *reinterpret_cast<desktop_xe_vm_bind *>(bytes.data());
    bind.hdr.cmd = DESKTOP_XE_VM_BIND;
    bind.vm_id = vm_;
    bind.num_binds = 1;
    bind.ops[0] = {.res_id = desktop_gpu_resource_command_id(buffer_),
                   .pat_index = kXePat,
                   .range = kBufferSize,
                   .addr = kBufferAddress,
                   .op = DRM_XE_VM_BIND_OP_MAP};
    auto *bound =
        reinterpret_cast<desktop_xe_result *>(answer(bind.hdr, sizeof(desktop_xe_result)));
    if (!send(bind.hdr, static_cast<uint32_t>(bytes.size())) || bound->ret) {
      failed = "VM_BIND could not map the buffer";
      return false;
    }
    return true;
  }

  // A queue on `engine`'s first instance of GT `gt`, at normal priority: its ID and its timeline,
  // or nothing if the driver refused it.
  struct Queue {
    uint32_t id = 0;
    uint32_t timeline = 0;
  };
  Queue createQueue(uint16_t engineClass, uint16_t gt) {
    std::vector<uint8_t> bytes(sizeof(desktop_xe_exec_queue_create) + sizeof(desktop_xe_engine));
    auto &create = *reinterpret_cast<desktop_xe_exec_queue_create *>(bytes.data());
    create.hdr.cmd = DESKTOP_XE_EXEC_QUEUE_CREATE;
    create.vm_id = vm_;
    create.width = 1;
    create.num_placements = 1;
    create.priority = 1;
    create.instances[0] = {.engine_class = engineClass, .engine_instance = 0, .gt_id = gt};
    auto *created = reinterpret_cast<desktop_xe_exec_queue_create_response *>(
        answer(create.hdr, sizeof(desktop_xe_exec_queue_create_response)));
    if (!send(create.hdr, static_cast<uint32_t>(bytes.size())) || created->ret) {
      return {};
    }
    return {created->exec_queue_id, created->timeline};
  }

  volatile uint32_t &dword(uint32_t offset) {
    return *reinterpret_cast<volatile uint32_t *>(cpu_ + offset);
  }

  // Writes `dwords` at `offset` in the buffer.
  void write(uint32_t offset, const std::vector<uint32_t> &dwords) {
    for (size_t index = 0; index < dwords.size(); ++index) {
      dword(offset + 4 * static_cast<uint32_t>(index)) = dwords[index];
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }

  // An EXEC of the batch at `offset` on `queue`. False if the driver refused it.
  bool submit(const Queue &queue, uint32_t offset) {
    desktop_xe_exec exec{};
    exec.hdr.cmd = DESKTOP_XE_EXEC;
    exec.exec_queue_id = queue.id;
    exec.num_batch_buffer = 1;
    exec.address = kBufferAddress + offset;
    exec.hdr.len = sizeof(exec);
    exec.hdr.seqno = ++seqno_;
    return !desktop_gpu_submit(context_, &exec, sizeof(exec), queue.timeline, nullptr, 0,
                               &completion_);
  }

  // As Client::wait.
  int wait(uint32_t timeline, std::chrono::milliseconds limit) {
    auto start = Clock::now();
    for (;;) {
      auto generation = desktop_gpu_progress_generation(context_);
      auto done = desktop_gpu_completed(context_, timeline, completion_);
      if (done) {
        return (done > 0) ? 1 : -1;
      }
      auto left =
          limit - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
      if (left.count() <= 0) {
        return 0;
      }
      desktop_gpu_wait_progress(context_, generation,
                                static_cast<uint64_t>(left.count()) * 1'000'000);
    }
  }

  // Whether the driver banned the queue on `timeline`.
  bool banned(uint32_t timeline) const {
    return (__atomic_load_n(&shared_->banned_timelines, __ATOMIC_ACQUIRE) >> timeline) & 1;
  }

private:
  // As Client::answer.
  uint8_t *answer(desktop_xe_request &request, uint32_t size) {
    size = (size + 7) & ~7u;
    auto *memory = reinterpret_cast<uint8_t *>(shared_) + shared_->rsp_mem_offset;
    if (next_ + size > kResponseSize - shared_->rsp_mem_offset) {
      next_ = 0;
    }
    request.rsp_off = next_;
    next_ += size;
    memset(memory + request.rsp_off, 0, size);
    reinterpret_cast<desktop_xe_response *>(memory + request.rsp_off)->len = size;
    return memory + request.rsp_off;
  }

  // Sends `request`, `length` bytes, on timeline 0. False if the driver refused it.
  bool send(desktop_xe_request &request, uint32_t length) {
    request.len = length;
    request.seqno = ++seqno_;
    if (desktop_gpu_submit(context_, &request, length, 0, nullptr, 0, &completion_)) {
      return false;
    }
    return __atomic_load_n(&shared_->seqno, __ATOMIC_ACQUIRE) == seqno_;
  }

  desktop_gpu_context *context_;
  desktop_gpu_resource *responses_ = nullptr;
  desktop_xe_shared *shared_ = nullptr;
  desktop_gpu_resource *buffer_ = nullptr;
  volatile uint8_t *cpu_ = nullptr;
  uint32_t vm_ = 0;
  uint32_t next_ = 0;
  uint32_t seqno_ = 0;
  uint64_t completion_ = 0;
};

// The batch that hangs rcs0 `way`'s way, written at kXeHangBatch.
void writeXeHang(XeClient &client, const Way &way) {
  auto self = kBufferAddress + kXeHangBatch;
  auto loop = std::vector<uint32_t>{kMiBatchBufferStart, static_cast<uint32_t>(self),
                                    static_cast<uint32_t>(self >> 32)};
  switch (way.hang) {
  case Hang::kLoop:
    loop.insert(loop.begin(), kMiArbCheck);
    client.write(kXeHangBatch, loop);
    return;
  case Hang::kSpin:
    loop.insert(loop.begin(), kMiNoop);
    client.write(kXeHangBatch, loop);
    return;
  case Hang::kXeFault:
    client.write(kXeHangBatch,
                 {kMiStoreDataImm, static_cast<uint32_t>(kUnmappedAddress),
                  static_cast<uint32_t>(kUnmappedAddress >> 32), 0x6a6a6a6a, kMiBatchBufferEnd});
    return;
  default:
    return;
  }
}

// A store of `value` to the buffer at `target` on a new queue on `engineClass` of GT `gt`. True
// if it completed within a second, the value landed, and the queue was not banned.
bool xeWrites(XeClient &client, uint16_t engineClass, uint16_t gt, uint32_t offset, uint32_t target,
              uint32_t value) {
  auto queue = client.createQueue(engineClass, gt);
  if (!queue.id) {
    return false;
  }
  client.dword(target) = 0;
  client.write(offset,
               {kMiStoreDataImm, static_cast<uint32_t>(kBufferAddress + target),
                static_cast<uint32_t>((kBufferAddress + target) >> 32), value, kMiBatchBufferEnd});
  return client.submit(queue, offset) &&
         (client.wait(queue.timeline, std::chrono::seconds(1)) > 0) &&
         (client.dword(target) == value) && !client.banned(queue.timeline);
}

int usage() {
  fprintf(stderr, "usage: gpuhang <way>\n");
  fprintf(stderr, "On the AMD GPU:\n");
  for (const auto &way : kAmdWays) {
    fprintf(stderr, "  %-7s %s\n", way.name, way.description);
  }
  fprintf(stderr, "On the Intel GPU:\n");
  for (const auto &way : kIntelWays) {
    fprintf(stderr, "  %-7s %s\n", way.name, way.description);
  }
  return 1;
}

const Way *find(std::span<const Way> ways, std::string_view name) {
  for (const auto &way : ways) {
    if (name == way.name) {
      return &way;
    }
  }
  return nullptr;
}

void report(desktop_gpu *gpu, bool recovered) {
  char text[1024];
  if (desktop_gpu_power_report(gpu, text, sizeof(text)) >= 0) {
    fputs(text, stdout);
  }
  desktop_gpu_close(gpu);
  printf("gpuhang: the GPU %s.\n", recovered ? "recovered" : "did not recover");
}

void reportHang(int waited, Clock::time_point hung) {
  switch (waited) {
  case 1:
    printf("gpuhang: the submission completed after %lld ms, though it should not have.\n",
           millisecondsSince(hung));
    break;
  case -1:
    printf("gpuhang: the context was lost %lld ms after the submission.\n",
           millisecondsSince(hung));
    break;
  default:
    printf("gpuhang: the submission neither completed nor lost its context in %lld ms.\n",
           millisecondsSince(hung));
    break;
  }
  fflush(stdout);
}

// The Intel GPU hung `way`'s way from a context of its own, then a new context's work on rcs0 and
// vcs0, a few times, since a GT reset may still be coming.
int hangIntel(desktop_gpu *gpu, const Way &way) {
  desktop_gpu_capabilities capabilities{};
  desktop_gpu_get_capabilities(gpu, &capabilities);
  Clock::time_point hung;
  {
    XeClient client(gpu, "gpuhang", capabilities.max_timelines);
    const char *failed = nullptr;
    auto queue = client.start(failed) ? client.createQueue(DRM_XE_ENGINE_CLASS_RENDER, 0)
                                      : XeClient::Queue{};
    if (!queue.id) {
      fprintf(stderr, "gpuhang: %s.\n", failed ? failed : "EXEC_QUEUE_CREATE failed");
      desktop_gpu_close(gpu);
      return 1;
    }
    writeXeHang(client, way);
    printf("gpuhang: hanging the GPU: %s.\n", way.description);
    fflush(stdout);
    hung = Clock::now();
    if (!client.submit(queue, kXeHangBatch)) {
      fprintf(stderr, "gpuhang: the driver refused the submission.\n");
      desktop_gpu_close(gpu);
      return 1;
    }
    // The job timeout is 5 s, checked once a second, and a GT reset may follow 5 s on.
    reportHang(client.wait(queue.timeline, std::chrono::seconds(20)), hung);
    printf("gpuhang: the queue was %sbanned.\n", client.banned(queue.timeline) ? "" : "not ");
  }

  bool recovered = false;
  for (unsigned attempt = 1; !recovered && (attempt <= 5); ++attempt) {
    XeClient client(gpu, "gpuhang-after", capabilities.max_timelines);
    const char *failed = nullptr;
    if (!client.start(failed)) {
      printf("gpuhang: attempt %u, %lld ms after the hang: %s.\n", attempt, millisecondsSince(hung),
             failed);
    } else {
      auto render = xeWrites(client, DRM_XE_ENGINE_CLASS_RENDER, 0, kXeRenderBatch, kXeRenderValue,
                             0x6a000001);
      auto video = xeWrites(client, DRM_XE_ENGINE_CLASS_VIDEO_DECODE, 1, kXeVideoBatch,
                            kXeVideoValue, 0x6a000002);
      recovered = render && video;
      printf("gpuhang: attempt %u, %lld ms after the hang: rcs0 %s, vcs0 %s.\n", attempt,
             millisecondsSince(hung), render ? "ran" : "did not run",
             video ? "ran" : "did not run");
    }
    fflush(stdout);
    if (!recovered) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
  }
  report(gpu, recovered);
  return recovered ? 0 : 1;
}
} // namespace
} // namespace desktop

int main(int argc, char *argv[], char *[]) {
  using namespace desktop;
  if ((argc != 2) || (!find(kAmdWays, argv[1]) && !find(kIntelWays, argv[1]))) {
    return usage();
  }
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_XE_NATIVE);
    if (!gpu) {
      fprintf(stderr, "gpuhang: no AMD or Intel GPU is being served.\n");
      return 2;
    }
    if (const auto *way = find(kIntelWays, argv[1])) {
      return hangIntel(gpu, *way);
    }
    fprintf(stderr, "gpuhang: %s is not a way to hang the Intel GPU.\n", argv[1]);
    desktop_gpu_close(gpu);
    return usage();
  }
  const auto *way = find(kAmdWays, argv[1]);
  if (!way) {
    fprintf(stderr, "gpuhang: %s is not a way to hang the AMD GPU.\n", argv[1]);
    desktop_gpu_close(gpu);
    return usage();
  }
  desktop_gpu_capabilities capabilities{};
  desktop_gpu_get_capabilities(gpu, &capabilities);

  // The hang, from a context of its own.
  Clock::time_point hung;
  {
    Client client(gpu, "gpuhang", capabilities.max_timelines);
    const char *failed = nullptr;
    if (!client.start(failed)) {
      fprintf(stderr, "gpuhang: %s.\n", failed);
      desktop_gpu_close(gpu);
      return 1;
    }
    auto offset = (way->timeline == kGraphics) ? kGraphicsIndirect : kComputeIndirect;
    auto dwords = writeHang(client, *way, offset);
    printf("gpuhang: hanging the GPU: %s.\n", way->description);
    fflush(stdout);
    hung = Clock::now();
    if (!client.submit(way->timeline, offset, dwords)) {
      fprintf(stderr, "gpuhang: the driver refused the submission.\n");
      desktop_gpu_close(gpu);
      return 1;
    }
    reportHang(client.wait(way->timeline, std::chrono::seconds(15)), hung);
  }

  // A new context's work on both rings. One made while the GPU is still hung, or before a reset
  // that is coming, is lost with it, so a few are tried.
  bool recovered = false;
  for (unsigned attempt = 1; !recovered && (attempt <= 5); ++attempt) {
    Client client(gpu, "gpuhang-after", capabilities.max_timelines);
    const char *failed = nullptr;
    if (!client.start(failed)) {
      printf("gpuhang: attempt %u, %lld ms after the hang: %s.\n", attempt, millisecondsSince(hung),
             failed);
    } else {
      auto graphics = writes(client, kGraphics, kGraphicsIndirect, kGraphicsValue, 0x6a000001);
      auto compute = writes(client, kCompute, kComputeIndirect, kComputeValue, 0x6a000002);
      recovered = graphics && compute;
      printf("gpuhang: attempt %u, %lld ms after the hang: the graphics ring %s, the compute "
             "queue %s.\n",
             attempt, millisecondsSince(hung), graphics ? "ran" : "did not run",
             compute ? "ran" : "did not run");
    }
    fflush(stdout);
    if (!recovered) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
  }

  report(gpu, recovered);
  return recovered ? 0 : 1;
}
