/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux program that uses the GPU
 *   Desktop Test Suite
 **********************************************************/

// Runs in Linux in a virtual machine, and reaches the GPU as Mesa's amdgpu_virtio does: through
// Linux's virtio-gpu driver, with the amdgpu native-context protocol. Its commands write data to
// memory, which is all drivers/testgpu carries out, so it also runs on an AMD GPU. Built for
// Linux with no C library. testLinuxGpu in ../guests.cpp runs it.
//
//   gputest         buffers, submissions, sharing and a lost context; prints "ok"
//   gputest hold    prints "held" with a context made, waits for a line, and prints "works" or
//                   "lost" as the context then is

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ENABLE_DRM_AMDGPU 1
// clang-format off
#include <virtio/virtio-gpu/drm_hw.h>
#include <common/virtio/amdgpu_virtio_proto.h>
// clang-format on
#include <drm-uapi/amdgpu_drm.h>
#include <drm-uapi/virtgpu_drm.h>

#if defined(__x86_64__)
enum {
  kRead = 0,
  kWrite = 1,
  kClose = 3,
  kMmap = 9,
  kMunmap = 11,
  kIoctl = 16,
  kNanosleep = 35,
  kClone = 56,
  kWait4 = 61,
  kExitGroup = 231,
  kOpenat = 257,
  kPpoll = 271,
};

static long call(long number, long a, long b, long c, long d, long e, long f) {
  long result;
  register long r10 asm("r10") = d;
  register long r8 asm("r8") = e;
  register long r9 asm("r9") = f;
  asm volatile("syscall"
               : "=a"(result)
               : "a"(number), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
               : "rcx", "r11", "memory");
  return result;
}

asm(".globl _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call start\n");
#elif defined(__aarch64__)
enum {
  kIoctl = 29,
  kOpenat = 56,
  kClose = 57,
  kRead = 63,
  kWrite = 64,
  kPpoll = 73,
  kExitGroup = 94,
  kNanosleep = 101,
  kMunmap = 215,
  kClone = 220,
  kMmap = 222,
  kWait4 = 260,
};

static long call(long number, long a, long b, long c, long d, long e, long f) {
  register long x8 asm("x8") = number;
  register long x0 asm("x0") = a;
  register long x1 asm("x1") = b;
  register long x2 asm("x2") = c;
  register long x3 asm("x3") = d;
  register long x4 asm("x4") = e;
  register long x5 asm("x5") = f;
  asm volatile("svc #0"
               : "+r"(x0)
               : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
               : "memory");
  return x0;
}

asm(".globl _start\n_start:\n  mov x0, sp\n  bl start\n");
#endif

enum {
  kPage = 4096,
  // Linux's.
  kCurrentDirectory = -100,
  kReadWrite = 2,
  kCloseOnExec = 02000000,
  kProtectReadWrite = 3,
  kMapShared = 1,
  kPollIn = 1,
  kChildSignal = 17,
  // The amdgpu_virtio timeline of the graphics ring, the first after commands'.
  kGraphicsRing = 1,
  kRings = 64,
  // PM4's WRITE_DATA, to memory with its write confirmed.
  kWriteData = 0x37,
  kToMemory = (5 << 8) | (1 << 20),
  // Where this program puts its buffers in the GPU's address space, and where it puts none.
  kFirstAddress = 0x100000000,
  kNowhere = 0x700000000,
  kWorkers = 4,
  kRounds = 40,
};

void *memcpy(void *restrict to, const void *restrict from, size_t size) {
  for (size_t at = 0; at < size; ++at) {
    ((volatile uint8_t *)to)[at] = ((const uint8_t *)from)[at];
  }
  return to;
}

void *memset(void *to, int value, size_t size) {
  for (size_t at = 0; at < size; ++at) {
    ((volatile uint8_t *)to)[at] = (uint8_t)value;
  }
  return to;
}

static void say(const char *text) {
  size_t length = 0;
  while (text[length]) {
    ++length;
  }
  call(kWrite, 1, (long)text, (long)length, 0, 0, 0);
}

[[noreturn]] static void leave(int status) {
  for (;;) {
    call(kExitGroup, status, 0, 0, 0, 0, 0);
  }
}

// Says what did not work, with the number that tells how, and ends the program.
[[noreturn]] static void fail(const char *what, long value) {
  char digits[24];
  size_t at = sizeof(digits);
  digits[--at] = 0;
  digits[--at] = '\n';
  unsigned long rest = value < 0 ? -(unsigned long)value : (unsigned long)value;
  do {
    digits[--at] = (char)('0' + rest % 10);
    rest /= 10;
  } while (rest);
  if (value < 0) {
    digits[--at] = '-';
  }
  say(what);
  say(": ");
  say(digits + at);
  leave(1);
}

static void pause_(long nanoseconds) {
  struct {
    long seconds, nanoseconds;
  } time = {0, nanoseconds};
  call(kNanosleep, (long)&time, 0, 0, 0, 0, 0);
}

struct Gpu {
  int file;
  volatile struct amdvgpu_shmem *shared;
  uint32_t number;
  uint64_t blob;
  uint64_t address;
  uint32_t context;
};

struct Buffer {
  uint32_t handle;
  uint32_t resource;
  uint64_t size;
  volatile uint8_t *bytes;
  uint64_t address;
};

static void request(struct Gpu *gpu, unsigned long number, void *argument, const char *what) {
  long result = call(kIoctl, gpu->file, (long)number, (long)argument, 0, 0, 0);
  if (result < 0) {
    fail(what, result);
  }
}

// Submits a command, whose answer, if any, goes where answers start.
static void send(struct Gpu *gpu, struct vdrm_ccmd_req *command) {
  command->seqno = ++gpu->number;
  struct drm_virtgpu_execbuffer submission = {
      .flags = VIRTGPU_EXECBUF_RING_IDX,
      .size = command->len,
      .command = (uintptr_t)command,
  };
  request(gpu, DRM_IOCTL_VIRTGPU_EXECBUFFER, &submission, "submitting a command");
}

// Waits for the driver to have run every command sent.
static void settle(struct Gpu *gpu) {
  for (int tries = 0; (int32_t)(gpu->shared->base.seqno - gpu->number) < 0; ++tries) {
    if (tries == 100000) {
      fail("a command was not run", gpu->number);
    }
    pause_(100000);
  }
}

// Submits a command and returns its answer, `size` bytes long.
static volatile void *ask(struct Gpu *gpu, struct vdrm_ccmd_req *command, uint32_t size) {
  volatile struct vdrm_ccmd_rsp *answer =
      (volatile void *)((volatile uint8_t *)gpu->shared + gpu->shared->base.rsp_mem_offset);
  answer->len = size;
  send(gpu, command);
  settle(gpu);
  if (answer->len != size) {
    fail("an answer has the wrong size", answer->len);
  }
  return answer;
}

static struct Buffer allocate(struct Gpu *gpu, uint64_t size, uint64_t blob, void *command,
                              uint32_t length) {
  struct drm_virtgpu_resource_create_blob create = {
      .blob_mem = VIRTGPU_BLOB_MEM_HOST3D,
      .blob_flags = VIRTGPU_BLOB_FLAG_USE_MAPPABLE | VIRTGPU_BLOB_FLAG_USE_SHAREABLE,
      .size = size,
      .cmd_size = length,
      .cmd = (uintptr_t)command,
      .blob_id = blob,
  };
  request(gpu, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &create, "making a buffer");
  struct drm_virtgpu_map map = {.handle = create.bo_handle};
  request(gpu, DRM_IOCTL_VIRTGPU_MAP, &map, "mapping a buffer");
  long bytes =
      call(kMmap, 0, (long)size, kProtectReadWrite, kMapShared, gpu->file, (long)map.offset);
  if ((bytes < 0) && (bytes > -kPage)) {
    fail("mapping a buffer's memory", bytes);
  }
  return (struct Buffer){.handle = create.bo_handle,
                         .resource = create.res_handle,
                         .size = size,
                         .bytes = (volatile uint8_t *)bytes};
}

static int32_t place(struct Gpu *gpu, const struct Buffer *buffer, uint32_t operation) {
  struct amdgpu_ccmd_bo_va_op_req command = {
      .hdr = AMDGPU_CCMD(BO_VA_OP, sizeof(command)),
      .va = buffer->address,
      .vm_map_size = buffer->size,
      .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE,
      .res_id = buffer->resource,
      .op = operation,
  };
  volatile struct amdgpu_ccmd_rsp *answer = ask(gpu, &command.hdr, sizeof(*answer));
  return answer->ret;
}

// A buffer the GPU reaches at buffer.address, and this program at buffer.bytes.
static struct Buffer make(struct Gpu *gpu, uint64_t size) {
  struct amdgpu_ccmd_gem_new_req command = {
      .hdr = AMDGPU_CCMD(GEM_NEW, sizeof(command)),
      .blob_id = ++gpu->blob,
      .r = {.alloc_size = size, .phys_alignment = kPage, .preferred_heap = AMDGPU_GEM_DOMAIN_GTT},
  };
  command.hdr.seqno = ++gpu->number;
  struct Buffer buffer = allocate(gpu, size, gpu->blob, &command, sizeof(command));
  buffer.address = gpu->address;
  gpu->address += (size + 0xffffff) & ~(uint64_t)0xffffff;
  int32_t placed = place(gpu, &buffer, AMDGPU_VA_OP_MAP);
  if (placed) {
    fail("mapping a buffer for the GPU", placed);
  }
  return buffer;
}

static void discard(struct Gpu *gpu, struct Buffer *buffer) {
  int32_t removed = place(gpu, buffer, AMDGPU_VA_OP_UNMAP);
  if (removed) {
    fail("unmapping a buffer from the GPU", removed);
  }
  call(kMunmap, (long)buffer->bytes, (long)buffer->size, 0, 0, 0, 0);
  struct drm_gem_close close = {.handle = buffer->handle};
  request(gpu, DRM_IOCTL_GEM_CLOSE, &close, "freeing a buffer");
}

static struct Gpu open_(void) {
  struct Gpu gpu = {.address = kFirstAddress};
  gpu.file = (int)call(kOpenat, kCurrentDirectory, (long)"/dev/dri/renderD128",
                       kReadWrite | kCloseOnExec, 0, 0, 0);
  if (gpu.file < 0) {
    fail("opening the render node", gpu.file);
  }
  struct virgl_renderer_capset_drm capset = {};
  struct drm_virtgpu_get_caps describe = {
      .cap_set_id = VIRTGPU_DRM_CAPSET_DRM, .addr = (uintptr_t)&capset, .size = sizeof(capset)};
  request(&gpu, DRM_IOCTL_VIRTGPU_GET_CAPS, &describe, "reading what the GPU is");
  if (capset.context_type != VIRTGPU_DRM_CONTEXT_AMDGPU) {
    fail("the GPU speaks another protocol", capset.context_type);
  }
  static const char name[] = "gputest";
  struct drm_virtgpu_context_set_param parameters[] = {
      {VIRTGPU_CONTEXT_PARAM_CAPSET_ID, VIRTGPU_DRM_CAPSET_DRM},
      {VIRTGPU_CONTEXT_PARAM_NUM_RINGS, kRings},
      {VIRTGPU_CONTEXT_PARAM_DEBUG_NAME, (uintptr_t)name},
  };
  struct drm_virtgpu_context_init begin = {.num_params = 3,
                                           .ctx_set_params = (uintptr_t)parameters};
  request(&gpu, DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &begin, "making a context");
  gpu.shared = (volatile void *)allocate(&gpu, 16384, 0, nullptr, 0).bytes;
  struct amdgpu_ccmd_create_ctx_req command = {.hdr = AMDGPU_CCMD(CREATE_CTX, sizeof(command)),
                                               .priority = AMDGPU_CTX_PRIORITY_NORMAL};
  volatile struct amdgpu_ccmd_create_ctx_rsp *answer = ask(&gpu, &command.hdr, sizeof(*answer));
  if (answer->hdr.ret || !answer->ctx_id) {
    fail("making a context of the GPU's", answer->hdr.ret);
  }
  gpu.context = answer->ctx_id;
  return gpu;
}

// Has the GPU write `value` at `address`, with the packets in `packets`, and then the submission's
// number at the start of `packets`' last page. Returns a file that can be read once it has.
static int write_(struct Gpu *gpu, const struct Buffer *packets, uint64_t address, uint32_t value) {
  volatile uint32_t *words = (volatile uint32_t *)packets->bytes;
  words[0] = (3U << 30) | (3 << 16) | (kWriteData << 8);
  words[1] = kToMemory;
  words[2] = (uint32_t)address;
  words[3] = (uint32_t)(address >> 32);
  words[4] = value;
  // The rest to a multiple of eight, which the rings want.
  for (int at = 5; at < 8; ++at) {
    words[at] = 0xffff1000;
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  struct {
    struct amdgpu_ccmd_cs_submit_req request;
    struct {
      uint16_t chunk, words;
      uint32_t offset;
    } chunks[2];
    struct drm_amdgpu_cs_chunk_ib buffer;
    struct drm_amdgpu_cs_chunk_fence fence;
  } command = {
      .request = {.hdr = {.cmd = AMDGPU_CCMD_CS_SUBMIT, .len = sizeof(command)},
                  .ctx_id = gpu->context,
                  .num_chunks = 2,
                  .ring_idx = kGraphicsRing},
      .chunks = {{AMDGPU_CHUNK_ID_IB, sizeof(command.buffer) / 4, 0},
                 {AMDGPU_CHUNK_ID_FENCE, sizeof(command.fence) / 4, sizeof(command.buffer)}},
      .buffer = {.va_start = packets->address, .ib_bytes = 32, .ip_type = AMDGPU_HW_IP_GFX},
      .fence = {.handle = packets->resource, .offset = (uint32_t)packets->size - kPage},
  };
  command.request.hdr.seqno = ++gpu->number;
  struct drm_virtgpu_execbuffer submission = {
      .flags = VIRTGPU_EXECBUF_RING_IDX | VIRTGPU_EXECBUF_FENCE_FD_OUT,
      .size = sizeof(command),
      .command = (uintptr_t)&command,
      .ring_idx = kGraphicsRing,
  };
  request(gpu, DRM_IOCTL_VIRTGPU_EXECBUFFER, &submission, "submitting work");
  return submission.fence_fd;
}

static void wait_(int fence) {
  struct {
    int file;
    short events, seen;
  } entry = {fence, kPollIn, 0};
  struct {
    long seconds, nanoseconds;
  } limit = {20, 0};
  long ready = call(kPpoll, (long)&entry, 1, (long)&limit, 0, 0, 0);
  if (ready != 1) {
    fail("waiting for work", ready);
  }
  call(kClose, fence, 0, 0, 0, 0, 0);
}

static volatile uint32_t *word(const struct Buffer *buffer, uint64_t offset) {
  return (volatile uint32_t *)(buffer->bytes + offset);
}

// Has the GPU write to a buffer, and reads what it wrote.
static void check(struct Gpu *gpu, const struct Buffer *packets, const struct Buffer *data,
                  uint64_t offset, uint32_t value, const char *what) {
  wait_(write_(gpu, packets, data->address + offset, value));
  if (*word(data, offset) != value) {
    fail(what, *word(data, offset));
  }
}

// Makes, uses and frees buffers of many sizes, alongside others doing the same.
static void work(uint32_t seed) {
  struct Gpu gpu = open_();
  struct Buffer packets = make(&gpu, 2 * kPage);
  for (uint32_t round = 0; round < kRounds; ++round) {
    uint64_t size = (uint64_t)kPage * (1 + (seed * 7 + round * 13) % 600);
    struct Buffer data = make(&gpu, size);
    for (uint64_t at = 0; at < size; at += kPage) {
      if (*word(&data, at)) {
        fail("a new buffer is not empty", *word(&data, at));
      }
      *word(&data, at) = seed ^ (uint32_t)at;
    }
    check(&gpu, &packets, &data, size - 4, seed + round, "the GPU's word in a worker's buffer");
    for (uint64_t at = 0; at < size; at += kPage) {
      if ((at != size - 4) && (*word(&data, at) != (seed ^ (uint32_t)at))) {
        fail("a buffer's page is another's", (long)at);
      }
    }
    discard(&gpu, &data);
  }
  if (gpu.shared->async_error) {
    fail("a worker's context counts errors", gpu.shared->async_error);
  }
}

static void test(void) {
  struct Gpu gpu = open_();
  struct {
    struct amdgpu_ccmd_rsp header;
    struct drm_amdgpu_info_device device;
  } description;
  struct amdgpu_ccmd_query_info_req query = {
      .hdr = AMDGPU_CCMD(QUERY_INFO, sizeof(query)),
      .info = {.return_size = sizeof(description.device), .query = AMDGPU_INFO_DEV_INFO}};
  memcpy(&description, (const void *)ask(&gpu, &query.hdr, sizeof(description)),
         sizeof(description));
  if (description.header.ret || !description.device.device_id ||
      !description.device.cu_active_number) {
    fail("describing the GPU", description.header.ret);
  }

  struct Buffer packets = make(&gpu, 2 * kPage);
  struct Buffer data = make(&gpu, 3 << 20);
  check(&gpu, &packets, &data, 0, 0x12345678, "the GPU's word");
  check(&gpu, &packets, &data, data.size - 4, 0x9abcdef0, "the GPU's word at a buffer's end");
  if (*word(&packets, packets.size - kPage) != 2) {
    fail("the submission's number", *word(&packets, packets.size - kPage));
  }

  // The same memory in another program's context.
  struct Gpu other = open_();
  struct drm_prime_handle share = {.handle = data.handle, .flags = kCloseOnExec};
  request(&gpu, DRM_IOCTL_PRIME_HANDLE_TO_FD, &share, "sharing a buffer");
  struct drm_prime_handle take = {.fd = share.fd};
  request(&other, DRM_IOCTL_PRIME_FD_TO_HANDLE, &take, "taking a shared buffer");
  call(kClose, share.fd, 0, 0, 0, 0, 0);
  struct drm_virtgpu_resource_info described = {.bo_handle = take.handle};
  request(&other, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &described, "describing a shared buffer");
  struct Buffer taken = {.handle = take.handle,
                         .resource = described.res_handle,
                         .size = data.size,
                         .bytes = data.bytes,
                         .address = kFirstAddress + 0x40000000};
  int32_t placed = place(&other, &taken, AMDGPU_VA_OP_MAP);
  if (placed) {
    fail("mapping a shared buffer for the GPU", placed);
  }
  struct Buffer packetsToo = make(&other, 2 * kPage);
  check(&other, &packetsToo, &taken, kPage, 0x600df00d, "the GPU's word in a shared buffer");

  // Work that reaches memory no buffer is at loses its context and no other.
  wait_(write_(&other, &packetsToo, kNowhere, 1));
  for (int tries = 0; !other.shared->async_error; ++tries) {
    if (tries == 100000) {
      fail("a context outlived a fault", 0);
    }
    pause_(100000);
  }
  wait_(write_(&other, &packetsToo, taken.address, 1));
  settle(&other);
  if (*word(&data, 0) != 0x12345678) {
    fail("a lost context's work ran", *word(&data, 0));
  }
  call(kClose, other.file, 0, 0, 0, 0, 0);
  check(&gpu, &packets, &data, 2 * kPage, 0xfeedf00d, "the GPU's word after another's fault");

  long workers[kWorkers];
  for (uint32_t index = 0; index < kWorkers; ++index) {
    workers[index] = call(kClone, kChildSignal, 0, 0, 0, 0, 0);
    if (workers[index] < 0) {
      fail("starting a worker", workers[index]);
    }
    if (!workers[index]) {
      work(index + 1);
      leave(0);
    }
  }
  int failures = 0;
  for (uint32_t index = 0; index < kWorkers; ++index) {
    int status = 0;
    call(kWait4, workers[index], (long)&status, 0, 0, 0, 0);
    failures += status != 0;
  }
  if (failures) {
    fail("workers failed", failures);
  }
  check(&gpu, &packets, &data, 3 * kPage, 0x0ddba11, "the GPU's word after the workers");
  if (gpu.shared->async_error) {
    fail("the context counts errors", gpu.shared->async_error);
  }
  say("ok\n");
}

static void hold(void) {
  struct Gpu gpu = open_();
  struct Buffer packets = make(&gpu, 2 * kPage);
  struct Buffer data = make(&gpu, kPage);
  check(&gpu, &packets, &data, 0, 1, "the GPU's word");
  say("held\n");
  char line;
  call(kRead, 0, (long)&line, 1, 0, 0, 0);
  wait_(write_(&gpu, &packets, data.address, 2));
  settle(&gpu);
  say(gpu.shared->async_error ? "lost\n" : (*word(&data, 0) == 2 ? "works\n" : "wrong\n"));
}

[[noreturn]] void start(long *stack) {
  if (stack[0] > 1) {
    hold();
  } else {
    test();
  }
  leave(0);
}
