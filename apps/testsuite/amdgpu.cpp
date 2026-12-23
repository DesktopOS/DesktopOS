#include <amdgpu/protocol.h>
#include <atomic>
#include <base/log.h>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <gpu/native.h>
#include <span>
#include <string>
#include <unistd.h>
#include <vector>

namespace desktop {
namespace {

constexpr uint32_t kGraphics = 1;
constexpr uint32_t kCompute = 2;
// The video engine's decode ring, the next ring amdgpu_virtio numbers where the driver offers it.
constexpr uint32_t kVideoDecode = 3;
constexpr uint64_t kResponseSize = 64 * 1024;
constexpr uint64_t kBufferSize = 64 * 1024;

// Where the client puts its buffers: an ordinary address, and one in the high range, reached by the
// sign-extended addresses 32-bit pointers use (address32_hi).
constexpr uint64_t kVramAddress = 0x200000000;
constexpr uint64_t kGttAddress = 0x200100000;
constexpr uint64_t kHighAddress = 0xffff800000100000;
constexpr uint64_t kUnmappedAddress = 0x300000000;

// Offsets in the GTT buffer: the values each ring writes, and the user fences.
constexpr uint32_t kGraphicsValue = 0x100;
constexpr uint32_t kComputeValue = 0x104;
constexpr uint32_t kHighValue = 0x108;
constexpr uint32_t kUserFences = 0x800;

// PM4: WRITE_DATA of one dword to memory, confirmed, and the type-3 NOP that pads.
uint32_t packet3(uint32_t opcode, uint32_t count) {
  return (3u << 30) | ((count & 0x3fff) << 16) | (opcode << 8);
}
constexpr uint32_t kOpWriteData = 0x37;
constexpr uint32_t kNop = 0xffff1000;

// Prints an answer as tools/amdgpu-linux-query.c does, so the log can be compared with what Linux
// answered on the same machine.
void dump(const char *name, int result, const void *data, size_t size) {
  if (result) {
    base::logInfo("amdgpu query %s: result %d", name, result);
    return;
  }
  base::logInfo("amdgpu query %s: result 0, %zu bytes", name, size);
  const auto *bytes = static_cast<const uint8_t *>(data);
  std::string line;
  for (size_t at = 0; at < size; at += 4) {
    uint32_t word = 0;
    memcpy(&word, bytes + at, (size - at < 4) ? size - at : 4);
    char text[16];
    snprintf(text, sizeof(text), "%s%08x", line.empty() ? "  " : " ", word);
    line += text;
    if ((at % 32 == 28) || (at + 4 >= size)) {
      base::logInfo("%s", line.c_str());
      line.clear();
    }
  }
}

// One client of the native-context protocol, driving it as amdgpu_virtio does: commands with a
// sequence number and a place in the response memory, submitted through libgpu.
class Client {
public:
  explicit Client(desktop_gpu_context *context) : context_(context) {}

  bool start() {
    responses_ = desktop_gpu_resource_create(context_, VIRTGPU_BLOB_MEM_HOST3D,
                                             VIRTGPU_BLOB_FLAG_USE_MAPPABLE, 0, kResponseSize);
    size_t size = 0;
    shared_ =
        responses_
            ? static_cast<amdvgpu_shmem *>(desktop_gpu_resource_map(responses_, nullptr, &size))
            : nullptr;
    return shared_ && (size == kResponseSize) &&
           (shared_->base.rsp_mem_offset == sizeof(amdvgpu_shmem));
  }

  void stop() { desktop_gpu_resource_destroy(responses_); }

  const amdvgpu_shmem &shared() const { return *shared_; }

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

  uint64_t completion() const { return completion_; }

  // Waits up to a second for the last submission on `timeline` to complete. Past that it fails,
  // but waits up to ten seconds in all to say whether the completion was late or never came.
  bool wait(uint32_t timeline) {
    using Clock = std::chrono::steady_clock;
    auto start = Clock::now();
    for (;;) {
      auto generation = desktop_gpu_progress_generation(context_);
      auto done = desktop_gpu_completed(context_, timeline, completion_);
      auto waited = Clock::now() - start;
      auto late = waited > std::chrono::seconds(1);
      if (done && late) {
        base::logError("amdgpu native context: timeline %u reached %llu after %lld ms%s.", timeline,
                       static_cast<unsigned long long>(completion_ & 0xffffffff),
                       static_cast<long long>(
                           std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()),
                       (done < 0) ? ", the context lost" : "");
      }
      if (done) {
        return (done > 0) && !late;
      }
      if (waited > std::chrono::seconds(10)) {
        base::logError("amdgpu native context: timeline %u never reached %llu.", timeline,
                       static_cast<unsigned long long>(completion_ & 0xffffffff));
        return false;
      }
      desktop_gpu_wait_progress(context_, generation, 10'000'000);
    }
  }

  int query(drm_amdgpu_info info, void *out) {
    amdgpu_ccmd_query_info_req request{};
    request.hdr.cmd = AMDGPU_CCMD_QUERY_INFO;
    request.info = info;
    auto *answer = reinterpret_cast<amdgpu_ccmd_query_info_rsp *>(
        this->answer(request.hdr, sizeof(amdgpu_ccmd_query_info_rsp) + info.return_size));
    if (!send(request.hdr, sizeof(request))) {
      return -EIO;
    }
    memcpy(out, answer->payload, info.return_size);
    return answer->hdr.ret;
  }

  int simple(uint32_t query, void *out, uint32_t size) {
    drm_amdgpu_info info{};
    info.query = query;
    info.return_size = size;
    return this->query(info, out);
  }

private:
  desktop_gpu_context *context_;
  desktop_gpu_resource *responses_ = nullptr;
  amdvgpu_shmem *shared_ = nullptr;
  uint32_t next_ = 0;
  uint32_t seqno_ = 0;
  uint64_t completion_ = 0;
};

// A buffer made with GEM_NEW and claimed as a blob.
struct Bo {
  desktop_gpu_resource *resource = nullptr;
  uint32_t id = 0;
  volatile uint8_t *cpu = nullptr;
};

bool makeBuffer(Client &client, desktop_gpu_context *context, uint32_t blobId, uint32_t heap,
                Bo &bo, uint64_t size = kBufferSize, uint64_t alignment = 4096) {
  amdgpu_ccmd_gem_new_req request{};
  request.hdr.cmd = AMDGPU_CCMD_GEM_NEW;
  request.blob_id = blobId;
  request.r.alloc_size = size;
  request.r.phys_alignment = alignment;
  request.r.preferred_heap = heap;
  request.r.flags = AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED;
  if (!client.send(request.hdr, sizeof(request))) {
    return false;
  }
  bo.resource = desktop_gpu_resource_create(context, VIRTGPU_BLOB_MEM_HOST3D,
                                            VIRTGPU_BLOB_FLAG_USE_MAPPABLE, blobId, size);
  if (!bo.resource) {
    return false;
  }
  bo.id = desktop_gpu_resource_command_id(bo.resource);
  size_t mapped = 0;
  bo.cpu = static_cast<volatile uint8_t *>(desktop_gpu_resource_map(bo.resource, nullptr, &mapped));
  return bo.id && bo.cpu && (mapped == size);
}

int mapBuffer(Client &client, const Bo &bo, uint64_t address, uint32_t op) {
  amdgpu_ccmd_bo_va_op_req request{};
  request.hdr.cmd = AMDGPU_CCMD_BO_VA_OP;
  request.va = address;
  request.vm_map_size = kBufferSize;
  request.flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE;
  request.res_id = bo.id;
  request.op = op;
  auto *answer =
      reinterpret_cast<amdgpu_ccmd_rsp *>(client.answer(request.hdr, sizeof(amdgpu_ccmd_rsp)));
  return client.send(request.hdr, sizeof(request)) ? answer->ret : -EIO;
}

// The IP type amdgpu_virtio submits on one of the timelines above.
uint32_t ipType(uint32_t timeline) {
  return (timeline == kGraphics)  ? AMDGPU_HW_IP_GFX
         : (timeline == kCompute) ? AMDGPU_HW_IP_COMPUTE
                                  : AMDGPU_HW_IP_VCN_DEC;
}

// A CS_SUBMIT of one indirect buffer on `timeline`, with the buffer list, a user fence unless
// `fence` is null, and a dependency when `after` is nonzero, as amdgpu_virtio lays it out.
bool submit(Client &client, uint32_t context, uint32_t timeline, uint64_t ib, uint32_t dwords,
            const Bo &list0, const Bo &list1, const Bo *fence, uint32_t fenceOffset,
            uint32_t afterTimeline = 0, uint64_t after = 0) {
  struct Descriptor {
    uint16_t chunk;
    uint16_t dwords;
    uint32_t offset;
  };
  drm_amdgpu_cs_chunk_ib chunk{};
  chunk.va_start = ib;
  chunk.ib_bytes = dwords * 4;
  chunk.ip_type = ipType(timeline);
  drm_amdgpu_bo_list_entry list[2] = {{list0.id, 0}, {list1.id, 0}};
  drm_amdgpu_cs_chunk_fence fenceChunk{fence ? fence->id : 0, fenceOffset};
  drm_amdgpu_cs_chunk_dep dependency{};
  dependency.ip_type = ipType(afterTimeline);
  dependency.ctx_id = context;
  dependency.handle = after;

  std::vector<std::pair<uint16_t, std::vector<uint8_t>>> chunks;
  auto add = [&](uint16_t id, const void *data, size_t size) {
    chunks.emplace_back(id, std::vector<uint8_t>(static_cast<const uint8_t *>(data),
                                                 static_cast<const uint8_t *>(data) + size));
  };
  add(AMDGPU_CHUNK_ID_IB, &chunk, sizeof(chunk));
  add(AMDGPU_CHUNK_ID_BO_HANDLES, list, sizeof(list));
  if (fence) {
    add(AMDGPU_CHUNK_ID_FENCE, &fenceChunk, sizeof(fenceChunk));
  }
  if (after) {
    add(AMDGPU_CHUNK_ID_DEPENDENCIES, &dependency, sizeof(dependency));
  }

  std::vector<uint8_t> bytes(sizeof(amdgpu_ccmd_cs_submit_req) +
                             chunks.size() * sizeof(Descriptor));
  uint32_t offset = 0;
  for (size_t index = 0; index < chunks.size(); ++index) {
    Descriptor descriptor{chunks[index].first,
                          static_cast<uint16_t>(chunks[index].second.size() / 4), offset};
    memcpy(bytes.data() + sizeof(amdgpu_ccmd_cs_submit_req) + index * sizeof(Descriptor),
           &descriptor, sizeof(descriptor));
    offset += static_cast<uint32_t>(chunks[index].second.size());
  }
  for (const auto &entry : chunks) {
    bytes.insert(bytes.end(), entry.second.begin(), entry.second.end());
  }
  bytes.resize((bytes.size() + 7) & ~size_t{7});

  auto &request = *reinterpret_cast<amdgpu_ccmd_cs_submit_req *>(bytes.data());
  request.hdr.cmd = AMDGPU_CCMD_CS_SUBMIT;
  request.ctx_id = context;
  request.num_chunks = static_cast<uint32_t>(chunks.size());
  request.ring_idx = timeline;
  client.answer(request.hdr, sizeof(amdgpu_ccmd_rsp));
  return client.send(request.hdr, static_cast<uint32_t>(bytes.size()), timeline);
}

// Writes an indirect buffer at `at` that stores each value at its address, padded to 8 dwords.
uint32_t writeIb(volatile uint8_t *at,
                 std::initializer_list<std::pair<uint64_t, uint32_t>> writes) {
  uint32_t dwords = 0;
  auto emit = [&](uint32_t dword) {
    *reinterpret_cast<volatile uint32_t *>(at + 4 * dwords++) = dword;
  };
  for (const auto &[address, value] : writes) {
    emit(packet3(kOpWriteData, 3));
    emit((5u << 8) | (1u << 20));
    emit(static_cast<uint32_t>(address));
    emit(static_cast<uint32_t>(address >> 32));
    emit(value);
  }
  while (dwords % 8) {
    emit(kNop);
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return dwords;
}

uint32_t read32(const volatile uint8_t *at) {
  return *reinterpret_cast<const volatile uint32_t *>(at);
}
uint64_t read64(const volatile uint8_t *at) {
  return *reinterpret_cast<const volatile uint64_t *>(at);
}

// The video engine as a client reaches it, where the driver serves it: its rings and codecs, then a
// decode session created and destroyed from messages in `vram`, as Mesa's decoder hands the engine
// its messages, each completing on the decode ring's timeline, and a user fence on that ring
// refused, as amdgpu refuses one. Returns the failures.
int checkVideo(Client &client, uint32_t amdgpuContext, const Bo &vram, const Bo &gtt) {
  drm_amdgpu_info info{};
  info.query = AMDGPU_INFO_HW_IP_INFO;
  info.return_size = sizeof(drm_amdgpu_info_hw_ip);
  info.query_hw_ip.type = AMDGPU_HW_IP_VCN_DEC;
  drm_amdgpu_info_hw_ip ip{};
  if (client.query(info, &ip) || !ip.available_rings) {
    base::logInfo("amdgpu native context: no video engine.");
    return 0;
  }
  for (uint32_t type : {AMDGPU_INFO_VIDEO_CAPS_DECODE, AMDGPU_INFO_VIDEO_CAPS_ENCODE}) {
    drm_amdgpu_info_video_caps caps{};
    drm_amdgpu_info request{};
    request.query = AMDGPU_INFO_VIDEO_CAPS;
    request.return_size = sizeof(caps);
    request.video_cap.type = type;
    dump((type == AMDGPU_INFO_VIDEO_CAPS_DECODE) ? "VIDEO_CAPS decode" : "VIDEO_CAPS encode",
         client.query(request, &caps), &caps, sizeof(caps));
  }

  int failures = 0;
  auto check = [&](bool condition, const char *what) {
    if (!condition) {
      base::logError("amdgpu native context: %s.", what);
      ++failures;
    }
    return condition;
  };

  // amdgpu_vcn_dec_get_create_msg's and _destroy_msg's messages for session 3, in the VRAM
  // buffer's second and third pages, and an indirect buffer for each in its fourth, which writes
  // the message's address and command 0 to the VCPU's registers, then NOPs to 16 dwords. The
  // registers are vcn_1_0_offset.h's, in the UVD block's second segment at 0x7e00.
  constexpr uint32_t kSession = 3;
  constexpr uint32_t kData0 = 0x7e00 + 0x3c4;
  constexpr uint32_t kData1 = 0x7e00 + 0x3c5;
  constexpr uint32_t kCommand = 0x7e00 + 0x3c3;
  constexpr uint32_t kNoOp = 0x7e00 + 0x3ff;
  const uint32_t create[] = {0x28, 0x38, 0x1, 0x0, kSession, 0x0,   0x1,
                             0x28, 0x10, 0x0, 0x7, 0x0,      0x780, 0x440};
  const uint32_t destroy[] = {0x28, 0x18, 0x0, 0x2, kSession, 0x0};
  auto write = [](volatile uint8_t *at, std::span<const uint32_t> dwords) {
    for (size_t i = 0; i < dwords.size(); ++i) {
      *reinterpret_cast<volatile uint32_t *>(at + 4 * i) = dwords[i];
    }
  };
  write(vram.cpu + 0x1000, create);
  write(vram.cpu + 0x2000, destroy);
  for (uint32_t index = 0; index < 2; ++index) {
    auto message = kVramAddress + 0x1000 * (index + 1);
    uint32_t ib[16] = {kData0,   static_cast<uint32_t>(message),
                       kData1,   static_cast<uint32_t>(message >> 32),
                       kCommand, 0};
    for (size_t i = 6; i < 16; i += 2) {
      ib[i] = kNoOp;
    }
    write(vram.cpu + 0x3000 + 0x100 * index, ib);
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);

  bool ran = true;
  for (uint32_t index = 0; ran && (index < 2); ++index) {
    auto what = index ? "destroying a decode session" : "creating a decode session";
    char text[96];
    snprintf(text, sizeof(text), "the video engine's submission %s was refused", what);
    ran = check(submit(client, amdgpuContext, kVideoDecode, kVramAddress + 0x3000 + 0x100 * index,
                       16, vram, gtt, nullptr, 0),
                text);
    snprintf(text, sizeof(text), "the video engine's submission %s did not complete", what);
    ran = ran && check(client.wait(kVideoDecode), text);
  }
  if (ran) {
    base::logInfo(
        "amdgpu native context: the video engine created and destroyed a decode session.");
  }

  auto errors = client.shared().async_error;
  check(!submit(client, amdgpuContext, kVideoDecode, kVramAddress + 0x3000, 16, vram, gtt, &gtt,
                kUserFences),
        "a user fence on the video decode ring was accepted");
  check(client.shared().async_error == errors + 1, "the user fence's refusal was not reported");
  return failures;
}
} // namespace

// Drives the AMD GPU driver's amdgpu native-context server directly, as Mesa's amdgpu_virtio will:
// the capset, QUERY_INFO's answers (logged as tools/amdgpu-linux-query.c prints Linux's, to compare
// by eye), buffers in both heaps mapped at an ordinary and a high address, and indirect buffers on
// the graphics ring and the compute queue that write through them, with user fences and a
// dependency between the rings. Only where such a GPU exists: elsewhere it finds none and passes.
int testAmdGpuNative() {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    base::logInfo("amdgpu native context: no such GPU.");
    return 0;
  }

  int failures = 0;
  auto check = [&](bool condition, const char *what) {
    if (!condition) {
      base::logError("amdgpu native context: %s.", what);
      ++failures;
    }
    return condition;
  };

  desktop_gpu_capabilities capabilities{};
  desktop_gpu_get_capabilities(gpu, &capabilities);
  virgl_renderer_capset_drm capset{};
  if (!check(capabilities.capset_size == sizeof(capset), "the capset has the wrong size")) {
    desktop_gpu_close(gpu);
    return failures;
  }
  memcpy(&capset, capabilities.capset, sizeof(capset));
  check(capset.context_type == VIRTGPU_DRM_CONTEXT_AMDGPU, "the capset is not AMDGPU's");
  base::logInfo("amdgpu native context: %s, %s, DRM %u.%u.", capabilities.device,
                capset.u.amdgpu.marketing_name, capset.version_major, capset.version_minor);
  dump("capset gpu_info", 0, &capset.u.amdgpu.gpu_info, sizeof(capset.u.amdgpu.gpu_info));

  auto *context = desktop_gpu_context_create(gpu, "suite-amdgpu", capabilities.max_timelines);
  Client client(context);
  if (!check(context && client.start(), "no context and response memory")) {
    desktop_gpu_context_destroy(context);
    desktop_gpu_close(gpu);
    return failures;
  }

  drm_amdgpu_info_device device{};
  check(client.simple(AMDGPU_INFO_DEV_INFO, &device, sizeof(device)) == 0, "DEV_INFO failed");
  dump("DEV_INFO", 0, &device, sizeof(device));
  check((device.device_id == capset.u.amdgpu.gpu_info.asic_id) && device.cu_active_number &&
            (device.high_va_offset >> 32 == capset.u.amdgpu.address32_hi),
        "DEV_INFO disagrees with the capset");
  drm_amdgpu_memory_info memory{};
  dump("MEMORY", client.simple(AMDGPU_INFO_MEMORY, &memory, sizeof(memory)), &memory,
       sizeof(memory));
  drm_amdgpu_info_vram_gtt sizes{};
  dump("VRAM_GTT", client.simple(AMDGPU_INFO_VRAM_GTT, &sizes, sizeof(sizes)), &sizes,
       sizeof(sizes));
  uint32_t ibs[AMDGPU_HW_IP_NUM] = {};
  dump("MAX_IBS", client.simple(AMDGPU_INFO_MAX_IBS, ibs, sizeof(ibs)), ibs, sizeof(ibs));
  for (uint32_t type = 0; type < AMDGPU_HW_IP_NUM; ++type) {
    char name[32];
    drm_amdgpu_info info{};
    info.query = AMDGPU_INFO_HW_IP_INFO;
    info.return_size = sizeof(drm_amdgpu_info_hw_ip);
    info.query_hw_ip.type = type;
    drm_amdgpu_info_hw_ip ip{};
    snprintf(name, sizeof(name), "HW_IP_INFO type %u", type);
    dump(name, client.query(info, &ip), &ip, sizeof(ip));
    uint32_t count = 0;
    info.query = AMDGPU_INFO_HW_IP_COUNT;
    info.return_size = sizeof(count);
    snprintf(name, sizeof(name), "HW_IP_COUNT type %u", type);
    dump(name, client.query(info, &count), &count, sizeof(count));
  }
  for (uint32_t type = 0; type < 0x40; ++type) {
    char name[32];
    drm_amdgpu_info info{};
    info.query = AMDGPU_INFO_FW_VERSION;
    info.return_size = sizeof(drm_amdgpu_query_fw);
    info.query_fw.fw_type = type;
    uint8_t firmware[sizeof(drm_amdgpu_query_fw)] = {};
    auto result = client.query(info, firmware);
    if (result != -EINVAL) {
      snprintf(name, sizeof(name), "FW_VERSION type %u", type);
      dump(name, result, firmware, sizeof(firmware));
    }
  }
  uint64_t before = 0;
  uint64_t after = 0;
  client.simple(AMDGPU_INFO_TIMESTAMP, &before, sizeof(before));
  client.simple(AMDGPU_INFO_TIMESTAMP, &after, sizeof(after));
  check(after > before, "the GPU clock did not advance");

  amdgpu_ccmd_create_ctx_req create{};
  create.hdr.cmd = AMDGPU_CCMD_CREATE_CTX;
  auto *created = reinterpret_cast<amdgpu_ccmd_create_ctx_rsp *>(
      client.answer(create.hdr, sizeof(amdgpu_ccmd_create_ctx_rsp)));
  check(client.send(create.hdr, sizeof(create)) && !created->hdr.ret && created->ctx_id,
        "CREATE_CTX failed");
  auto amdgpuContext = created->ctx_id;

  Bo vram;
  Bo gtt;
  if (check(makeBuffer(client, context, 1, AMDGPU_GEM_DOMAIN_VRAM, vram) &&
                makeBuffer(client, context, 2, AMDGPU_GEM_DOMAIN_GTT, gtt),
            "GEM_NEW and createBlob did not make both buffers") &&
      check(!mapBuffer(client, vram, kVramAddress, AMDGPU_VA_OP_MAP) &&
                !mapBuffer(client, gtt, kGttAddress, AMDGPU_VA_OP_MAP) &&
                !mapBuffer(client, gtt, kHighAddress, AMDGPU_VA_OP_MAP),
            "BO_VA_OP could not map the buffers")) {
    // The graphics ring writes one value through each GTT mapping; the compute queue, after it,
    // another. Each submission's sequence goes to its user fence.
    auto dwords = writeIb(vram.cpu, {{kGttAddress + kGraphicsValue, 0x6a000001},
                                     {kHighAddress + kHighValue, 0x6a000003}});
    auto computeDwords = writeIb(vram.cpu + 0x100, {{kGttAddress + kComputeValue, 0x6a000002}});
    auto gfxFence = kUserFences;
    auto computeFence = kUserFences + 0x40;
    if (check(submit(client, amdgpuContext, kGraphics, kVramAddress, dwords, vram, gtt, &gtt,
                     gfxFence),
              "the graphics submission was refused")) {
      auto graphics = client.completion();
      check(client.wait(kGraphics), "the graphics submission did not complete");
      if (check(submit(client, amdgpuContext, kCompute, kVramAddress + 0x100, computeDwords, vram,
                       gtt, &gtt, computeFence, kGraphics, static_cast<uint32_t>(graphics)),
                "the compute submission was refused")) {
        check(client.wait(kCompute), "the compute submission did not complete");
      }
      base::logInfo("amdgpu native context: read %x, %x and %x; user fences %llx and %llx.",
                    read32(gtt.cpu + kGraphicsValue), read32(gtt.cpu + kComputeValue),
                    read32(gtt.cpu + kHighValue),
                    static_cast<unsigned long long>(read64(gtt.cpu + gfxFence)),
                    static_cast<unsigned long long>(read64(gtt.cpu + computeFence)));
      check((read32(gtt.cpu + kGraphicsValue) == 0x6a000001) &&
                (read32(gtt.cpu + kComputeValue) == 0x6a000002) &&
                (read32(gtt.cpu + kHighValue) == 0x6a000003),
            "the rings' writes did not land");
      check((read64(gtt.cpu + gfxFence) == 1) && (read64(gtt.cpu + computeFence) == 1),
            "the user fences are wrong");

      amdgpu_ccmd_cs_query_fence_status_req status{};
      status.hdr.cmd = AMDGPU_CCMD_CS_QUERY_FENCE_STATUS;
      status.ctx_id = amdgpuContext;
      status.ip_type = AMDGPU_HW_IP_GFX;
      status.fence = 1;
      auto *expired = reinterpret_cast<amdgpu_ccmd_cs_query_fence_status_rsp *>(
          client.answer(status.hdr, sizeof(amdgpu_ccmd_cs_query_fence_status_rsp)));
      check(client.send(status.hdr, sizeof(status)) && !expired->hdr.ret && expired->expired,
            "CS_QUERY_FENCE_STATUS does not report the graphics submission");
    }

    // Metadata round-trips.
    std::vector<uint8_t> bytes(sizeof(amdgpu_ccmd_set_metadata_req) + 8);
    auto &metadata = *reinterpret_cast<amdgpu_ccmd_set_metadata_req *>(bytes.data());
    metadata.hdr.cmd = AMDGPU_CCMD_SET_METADATA;
    metadata.tiling_info = 0x1234;
    metadata.res_id = vram.id;
    metadata.size_metadata = 8;
    metadata.umd_metadata[0] = 0xabcd;
    auto *set =
        reinterpret_cast<amdgpu_ccmd_rsp *>(client.answer(metadata.hdr, sizeof(amdgpu_ccmd_rsp)));
    check(client.send(metadata.hdr, static_cast<uint32_t>(bytes.size())) && !set->ret,
          "SET_METADATA failed");
    amdgpu_ccmd_bo_query_info_req query{};
    query.hdr.cmd = AMDGPU_CCMD_BO_QUERY_INFO;
    query.res_id = vram.id;
    auto *info = reinterpret_cast<amdgpu_ccmd_bo_query_info_rsp *>(
        client.answer(query.hdr, sizeof(amdgpu_ccmd_bo_query_info_rsp)));
    check(client.send(query.hdr, sizeof(query)) && !info->hdr.ret &&
              (info->info.alloc_size == kBufferSize) &&
              (info->info.preferred_heap == AMDGPU_GEM_DOMAIN_VRAM) &&
              (info->info.metadata.tiling_info == 0x1234) &&
              (info->info.metadata.umd_metadata[0] == 0xabcd),
          "BO_QUERY_INFO does not report the buffer");

    // An indirect buffer outside every mapping is refused, and counted as an asynchronous error.
    auto errors = client.shared().async_error;
    check(!submit(client, amdgpuContext, kGraphics, kUnmappedAddress, 8, vram, gtt, &gtt, gfxFence),
          "an unmapped indirect buffer was accepted");
    check(client.shared().async_error == errors + 1, "the refusal was not reported");

    failures += checkVideo(client, amdgpuContext, vram, gtt);

    check(!mapBuffer(client, gtt, kHighAddress, AMDGPU_VA_OP_UNMAP), "BO_VA_OP could not unmap");

    // A descriptor keeps the memory once the resource it was exported from is destroyed, as a
    // dma-buf does, and what is attached from it then is described as the buffer was.
    int descriptor = -1;
    if (check(!desktop_gpu_resource_export(vram.resource, &descriptor),
              "a buffer could not be exported")) {
      desktop_gpu_resource_destroy(vram.resource);
      vram = {};
      auto *attached = desktop_gpu_resource_attach(context, descriptor);
      close(descriptor);
      if (check(attached != nullptr, "a destroyed buffer's descriptor could not be attached")) {
        query.res_id = desktop_gpu_resource_command_id(attached);
        info = reinterpret_cast<amdgpu_ccmd_bo_query_info_rsp *>(
            client.answer(query.hdr, sizeof(amdgpu_ccmd_bo_query_info_rsp)));
        check(client.send(query.hdr, sizeof(query)) && !info->hdr.ret &&
                  (info->info.alloc_size == kBufferSize) &&
                  (info->info.metadata.tiling_info == 0x1234),
              "BO_QUERY_INFO does not report the attached buffer");
        desktop_gpu_resource_destroy(attached);
      }
    }
  }

  desktop_gpu_resource_destroy(vram.resource);
  desktop_gpu_resource_destroy(gtt.resource);
  client.stop();
  desktop_gpu_context_destroy(context);
  desktop_gpu_close(gpu);
  base::logInfo("amdgpu native context: %d failure(s).", failures);
  return failures;
}

// Presents frame buffer memory on the display the AMD GPU drives, as a Vulkan program presenting
// its own frames does: two buffers of the display's mode, drawn through the gpu device and filled
// red and blue through their mappings, are refused there, then imported through the display's GPU
// and shown in turn through the imports. Each presentation must complete on the timeline present
// names, one flip at a time, so completions come a frame apart; a buffer of the wrong size is
// refused; a green buffer in the GPU's tiled layout is shown, and one whose rows are not whole
// tiles refused; and destroying the buffers returns the screen to the CPU surface. Only where the
// GPU presents: elsewhere it finds none and passes. See drivers/gpu.md and
// drivers/amdgpu/README.md, The display engine.
int testAmdGpuPresentation(uint32_t width, uint32_t height) {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    base::logInfo("amdgpu presentation: no such GPU.");
    return 0;
  }

  int failures = 0;
  auto check = [&](bool condition, const char *what) {
    if (!condition) {
      base::logError("amdgpu presentation: %s.", what);
      ++failures;
    }
    return condition;
  };

  // The panel is output 0, which the buffers are made for.
  auto *display = desktop_gpu_open_display();
  desktop_gpu_capabilities shown{};
  desktop_gpu_display_output outputs[8];
  uint32_t outputCount = std::size(outputs);
  if (!check(display && !desktop_gpu_get_capabilities(display, &shown) &&
                 (shown.protocol == DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE) &&
                 !desktop_gpu_display_outputs(display, outputs, &outputCount) && outputCount &&
                 (outputs[0].identifier == 0) && (outputs[0].width == width) &&
                 (outputs[0].height == height),
             "the display's GPU is not the AMD GPU in the panel's mode")) {
    desktop_gpu_close(display);
    desktop_gpu_close(gpu);
    return failures;
  }

  desktop_gpu_capabilities capabilities{};
  desktop_gpu_get_capabilities(gpu, &capabilities);
  auto *context = desktop_gpu_context_create(gpu, "suite-present", capabilities.max_timelines);
  Client client(context);
  if (!check(context && client.start(), "no context and response memory")) {
    desktop_gpu_context_destroy(context);
    desktop_gpu_close(display);
    desktop_gpu_close(gpu);
    return failures;
  }

  // A buffer as the display's GPU sees it: exported as a descriptor, as a dma-buf is, and imported
  // through the display's GPU, as the Vulkan window-system code imports what it presents.
  auto showable = [&](const Bo &bo) -> desktop_gpu_resource * {
    int descriptor = -1;
    if (!bo.resource || desktop_gpu_resource_export(bo.resource, &descriptor)) {
      return nullptr;
    }
    auto *imported = desktop_gpu_resource_import(display, descriptor);
    close(descriptor);
    return imported;
  };

  uint32_t stride = width * 4;
  uint64_t size = (uint64_t{stride} * height + 4095) & ~uint64_t{4095};
  Bo buffers[2];
  desktop_gpu_resource *imports[2] = {};
  Bo tiled;
  desktop_gpu_resource *tiledImport = nullptr;
  Bo compressed;
  desktop_gpu_resource *compressedImport = nullptr;
  const uint32_t colors[2] = {0x00c00000, 0x000000c0};
  if (check(makeBuffer(client, context, 1, AMDGPU_GEM_DOMAIN_VRAM, buffers[0], size) &&
                makeBuffer(client, context, 2, AMDGPU_GEM_DOMAIN_VRAM, buffers[1], size),
            "GEM_NEW and createBlob did not make both buffers") &&
      check((imports[0] = showable(buffers[0])) && (imports[1] = showable(buffers[1])),
            "the buffers could not be imported through the display's GPU")) {
    for (size_t which = 0; which < 2; ++which) {
      auto *pixels = reinterpret_cast<volatile uint32_t *>(buffers[which].cpu);
      for (uint64_t pixel = 0; pixel < uint64_t{stride / 4} * height; ++pixel) {
        pixels[pixel] = colors[which];
      }
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);

    // The screen is the display's: drawn through the gpu device, a buffer is not shown from there.
    desktop_gpu_presentation drawn{width, height, DESKTOP_GPU_FORMAT_B8G8R8X8, stride, 0};
    uint32_t timeline = 0;
    uint64_t completion = 0;
    check(desktop_gpu_resource_present(buffers[0].resource, &drawn, &timeline, &completion) != 0,
          "a buffer was presented through the gpu device");

    // One pixel short of the mode is not the mode.
    desktop_gpu_presentation wrong{width - 1, height, DESKTOP_GPU_FORMAT_B8G8R8X8, stride, 0};
    check(desktop_gpu_resource_present(imports[0], &wrong, &timeline, &completion) != 0,
          "a buffer that is not the mode was presented");

    // Completions are on the timeline of the context that made the buffer, whichever channel
    // presented it.
    using Clock = std::chrono::steady_clock;
    constexpr int kRounds = 6;
    std::vector<long long> intervals;
    auto last = Clock::now();
    for (int round = 0; round < kRounds; ++round) {
      desktop_gpu_presentation presentation{width, height, DESKTOP_GPU_FORMAT_B8G8R8X8, stride, 0};
      if (!check(desktop_gpu_resource_present(imports[round % 2], &presentation, &timeline,
                                              &completion) == 0,
                 "a buffer of the display's mode was refused")) {
        break;
      }
      if (!check(timeline != 0, "presentation completes as it answers, not at a flip")) {
        break;
      }
      auto start = Clock::now();
      int done = 0;
      while (!(done = desktop_gpu_completed(context, timeline, completion)) &&
             (Clock::now() - start < std::chrono::seconds(1))) {
        auto generation = desktop_gpu_progress_generation(context);
        if (!(done = desktop_gpu_completed(context, timeline, completion))) {
          desktop_gpu_wait_progress(context, generation, 10'000'000);
        }
      }
      if (!check(done > 0, "a presentation did not complete within a second")) {
        break;
      }
      auto now = Clock::now();
      intervals.push_back(
          std::chrono::duration_cast<std::chrono::microseconds>(now - last).count());
      last = now;
    }

    std::string list;
    for (auto interval : intervals) {
      list += " " + std::to_string(interval);
    }
    base::logInfo("amdgpu presentation: %zu flips on timeline %u, us from each to the next:%s.",
                  intervals.size(), timeline, list.c_str());

    // The layouts the GPU offers: 64 KB tiles of 128x128 pixels, which a solid color fills the
    // same whatever the order of pixels within them, and the same tiles with DCC
    // (drivers/amdgpu/surfaces.h), told apart by the modifier's DCC bit (AMD_FMT_MOD_DCC_SHIFT).
    constexpr uint64_t kModifierDcc = uint64_t{1} << 13;
    uint64_t tiledModifier = 0;
    uint64_t compressedModifier = 0;
    for (size_t index = 0; index < shown.present_modifier_count; ++index) {
      auto modifier = shown.present_modifiers[index];
      (modifier & kModifierDcc ? compressedModifier : tiledModifier) = modifier;
    }
    constexpr uint32_t kTile = 128;
    uint32_t tiledStride = (width + kTile - 1) / kTile * kTile * 4;
    uint64_t tiledSize = uint64_t{tiledStride} * ((height + kTile - 1) / kTile * kTile);
    if (check(tiledModifier != 0, "the display's GPU offers no tiled layout") &&
        check(makeBuffer(client, context, 3, AMDGPU_GEM_DOMAIN_VRAM, tiled, tiledSize, 65536),
              "GEM_NEW and createBlob did not make the tiled buffer") &&
        check(tiledImport = showable(tiled),
              "the tiled buffer could not be imported through the display's GPU")) {
      auto *pixels = reinterpret_cast<volatile uint32_t *>(tiled.cpu);
      for (uint64_t pixel = 0; pixel < tiledSize / 4; ++pixel) {
        pixels[pixel] = 0x0000c000;
      }
      std::atomic_thread_fence(std::memory_order_seq_cst);

      auto modifier = tiledModifier;
      desktop_gpu_presentation ragged{
          width, height, DESKTOP_GPU_FORMAT_B8G8R8X8, tiledStride + 4, 0, 0, modifier};
      check(desktop_gpu_resource_present(tiledImport, &ragged, &timeline, &completion) != 0,
            "a tiled buffer whose rows are not whole tiles was presented");

      // Waiting for it to be on the screen, as the Vulkan window-system code does.
      desktop_gpu_presentation presentation{width,       height, DESKTOP_GPU_FORMAT_B8G8R8X8,
                                            tiledStride, 0,      DESKTOP_GPU_PRESENT_WAIT,
                                            modifier};
      auto start = Clock::now();
      check(desktop_gpu_resource_present(tiledImport, &presentation, &timeline, &completion) == 0,
            "a tiled buffer could not be presented");
      auto waited =
          std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
      check(desktop_gpu_completed(context, timeline, completion) > 0,
            "a waited presentation returned before it completed");
      base::logInfo("amdgpu presentation: a tiled buffer (modifier %016llx) was on the screen %lld "
                    "us after presenting it.",
                    static_cast<unsigned long long>(modifier), static_cast<long long>(waited));
    }

    // The compressed layout, with its metadata after the pixels, from the next 64 KB tile, where
    // Mesa puts it: one byte of 0xff, DCC's uncompressed code, for each 256 bytes of pixels, in
    // rows of whole 512-pixel blocks. The display then reads the pixels as they are.
    constexpr uint32_t kMetaBlock = 512;
    uint32_t metaPitch = (width + kMetaBlock - 1) / kMetaBlock * kMetaBlock;
    uint64_t metaSize =
        uint64_t{metaPitch} * ((height + kMetaBlock - 1) / kMetaBlock * kMetaBlock) / 64;
    uint64_t compressedSize = tiledSize + ((metaSize + 65535) & ~uint64_t{65535});
    if (check(compressedModifier != 0, "the display's GPU offers no compressed layout") &&
        check(makeBuffer(client, context, 4, AMDGPU_GEM_DOMAIN_VRAM, compressed, compressedSize,
                         65536),
              "GEM_NEW and createBlob did not make the compressed buffer") &&
        check(compressedImport = showable(compressed),
              "the compressed buffer could not be imported through the display's GPU")) {
      auto *pixels = reinterpret_cast<volatile uint32_t *>(compressed.cpu);
      for (uint64_t pixel = 0; pixel < tiledSize / 4; ++pixel) {
        pixels[pixel] = 0x00c0c000;
      }
      for (uint64_t word = tiledSize / 4; word < compressedSize / 4; ++word) {
        pixels[word] = 0xffffffff;
      }
      std::atomic_thread_fence(std::memory_order_seq_cst);

      desktop_gpu_presentation presentation{
          .width = width,
          .height = height,
          .format = DESKTOP_GPU_FORMAT_B8G8R8X8,
          .stride = tiledStride,
          .offset = 0,
          .flags = DESKTOP_GPU_PRESENT_WAIT,
          .modifier = compressedModifier,
          .output = 0,
          .meta_offset = static_cast<uint32_t>(tiledSize),
          .meta_pitch = metaPitch,
      };
      auto narrow = presentation;
      narrow.meta_pitch = metaPitch - kMetaBlock;
      check(desktop_gpu_resource_present(compressedImport, &narrow, &timeline, &completion) != 0,
            "a compressed buffer with metadata narrower than the mode was presented");
      auto bare = presentation;
      bare.meta_offset = 0;
      bare.meta_pitch = 0;
      check(desktop_gpu_resource_present(compressedImport, &bare, &timeline, &completion) != 0,
            "a compressed buffer without metadata was presented");

      auto start = Clock::now();
      check(desktop_gpu_resource_present(compressedImport, &presentation, &timeline, &completion) ==
                0,
            "a compressed buffer could not be presented");
      auto waited =
          std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
      check(desktop_gpu_completed(context, timeline, completion) > 0,
            "a waited compressed presentation returned before it completed");
      base::logInfo("amdgpu presentation: a compressed buffer (modifier %016llx) was on the screen "
                    "%lld us after presenting it.",
                    static_cast<unsigned long long>(compressedModifier),
                    static_cast<long long>(waited));
    }
  }

  // Closing the imports leaves the buffers, which are still the context's. Destroying a buffer on
  // the screen puts the CPU surface back first.
  for (auto *imported : imports) {
    if (imported) {
      desktop_gpu_resource_destroy(imported);
    }
  }
  if (tiledImport) {
    desktop_gpu_resource_destroy(tiledImport);
  }
  if (compressedImport) {
    desktop_gpu_resource_destroy(compressedImport);
  }
  desktop_gpu_resource_destroy(buffers[0].resource);
  desktop_gpu_resource_destroy(buffers[1].resource);
  desktop_gpu_resource_destroy(tiled.resource);
  desktop_gpu_resource_destroy(compressed.resource);
  client.stop();
  desktop_gpu_context_destroy(context);
  desktop_gpu_close(display);
  desktop_gpu_close(gpu);
  base::logInfo("amdgpu presentation: %d failure(s).", failures);
  return failures;
}
} // namespace desktop
