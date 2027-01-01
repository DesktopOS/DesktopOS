/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What an Apple GPU does for a client
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "client.h"

#include "gpu.h"
#include "submitting.h"

#include <algorithm>
#include <base/error.h>
#include <cerrno>
#include <cstring>
#include <exception>
#include <iterator>
#include <utility>

namespace desktop::apple_gpu {
namespace {
// What the tiler's buffer is made of has to be aligned to this, and everything else is.
constexpr size_t kOwnAlignment = 0x8000;
constexpr size_t kGpuStep = 512u << 10;
constexpr size_t kSharedStep = 64u << 10;

constexpr uint64_t roundUp(uint64_t value, uint64_t to) { return (value + to - 1) & ~(to - 1); }
constexpr uint64_t roundDown(uint64_t value, uint64_t to) { return value & ~(to - 1); }

// Where the firmware's half of the driver's part starts.
uint64_t middle(uint64_t start, uint64_t end) {
  return roundDown(start + (end - start) / 2, kOwnAlignment);
}

// Commands follow one another, each after a header that says how long it is. What a shorter one
// leaves out is zero.
class Reader {
public:
  explicit Reader(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  bool done() const { return bytes_.empty(); }
  bool next(drm_asahi_cmd_header &header) {
    if (bytes_.size() < sizeof(header)) {
      return false;
    }
    std::memcpy(&header, bytes_.data(), sizeof(header));
    bytes_ = bytes_.subspan(sizeof(header));
    if (header.size > bytes_.size()) {
      return false;
    }
    body_ = bytes_.first(header.size);
    bytes_ = bytes_.subspan(header.size);
    return true;
  }
  std::span<const uint8_t> body() const { return body_; }

  template <typename Command> Command command() const {
    Command command{};
    std::memcpy(&command, body_.data(), std::min(sizeof(command), body_.size()));
    return command;
  }
  // Whether there is nothing in it this does not know.
  template <typename Command> bool known() const {
    return (body_.size() <= sizeof(Command)) ||
           std::all_of(body_.begin() + sizeof(Command), body_.end(),
                       [](uint8_t byte) { return !byte; });
  }

private:
  std::span<const uint8_t> bytes_;
  std::span<const uint8_t> body_;
};

bool valid(const drm_asahi_timestamp &time, const TimeBuffers &times) {
  if (!time.handle) {
    return true;
  }
  auto found = times.find(time.handle);
  return (found != times.end()) && !(time.offset % sizeof(uint64_t)) &&
         (time.offset <= found->second->size() - sizeof(uint64_t));
}
bool valid(const drm_asahi_timestamps &both, const TimeBuffers &times) {
  return valid(both.start, times) && valid(both.end, times);
}

firmware::Attachments attachments(std::span<const uint8_t> body) {
  firmware::Attachments attachments{};
  attachments.count = static_cast<uint32_t>(body.size() / sizeof(drm_asahi_attachment));
  for (uint32_t i = 0; i < attachments.count; ++i) {
    drm_asahi_attachment from;
    std::memcpy(&from, body.data() + i * sizeof(from), sizeof(from));
    constexpr unsigned kLineShift = 7;
    attachments.list[i] = {
        .address = from.pointer,
        .size = static_cast<uint32_t>((from.size + (1u << kLineShift) - 1) >> kLineShift),
        .unknownC = 0x17,
        .unknownE = 1};
  }
  return attachments;
}
} // namespace

ClientSpace::ClientSpace(Gpu &gpu, uint64_t start, uint64_t end,
                         std::shared_ptr<const base::Process> payer)
    : gpu_(gpu), start_(start), end_(end),
      page_(gpu.device(), kPage, Buffer::Use::kDriver, payer.get()), space_(gpu.mmu()),
      gpuHeap_(gpu.device(), space_, roundUp(start, kOwnAlignment), middle(start, end),
               protection::kGpu, kGpuStep, kOwnAlignment, payer),
      sharedHeap_(gpu.device(), space_, middle(start, end), roundDown(end, kOwnAlignment),
                  protection::kBothShared, kSharedStep, kOwnAlignment, payer) {
  if (!space_.map(kFirmwarePage, page_, 0, kPage, protection::kGpu)) {
    base::raise(SystemCallError::kNoMemory);
  }
}

ClientSpace::~ClientSpace() = default;

bool ClientSpace::allowed(uint64_t address, uint64_t size) const {
  if (!size || ((address | size) % kPage) || (address < kClientStart) || (address >= kClientEnd) ||
      (size > kClientEnd - address)) {
    return false;
  }
  return (address >= end_) || (address + size <= start_);
}

bool ClientSpace::map(uint64_t address, uint64_t size, std::shared_ptr<Buffer> memory,
                      uint64_t offset, Protection protection, bool onePage) {
  auto used = onePage ? kPage : size;
  if (!allowed(address, size) || (offset % kPage) || (offset > memory->size()) ||
      (used > memory->size() - offset)) {
    return false;
  }
  clear(address, size);
  if (onePage ? !space_.mapOver(address, *memory, offset, size, protection)
              : !space_.map(address, *memory, offset, size, protection)) {
    return false;
  }
  mappings_[address] = {.size = size, .offset = offset, .memory = std::move(memory)};
  return true;
}

bool ClientSpace::unmap(uint64_t address, uint64_t size) {
  if (!allowed(address, size)) {
    return false;
  }
  clear(address, size);
  return true;
}

void ClientSpace::unmap(const Buffer &memory) {
  for (auto mapping = mappings_.begin(); mapping != mappings_.end();) {
    if (mapping->second.memory.get() == &memory) {
      space_.unmap(mapping->first, mapping->second.size);
      mapping = mappings_.erase(mapping);
    } else {
      ++mapping;
    }
  }
}

// The parts of a mapping outside the range stay. The memory goes only once the GPU has let go of
// its translations.
void ClientSpace::clear(uint64_t address, uint64_t size) {
  auto end = address + size;
  auto first = mappings_.upper_bound(address);
  if ((first != mappings_.begin()) &&
      (std::prev(first)->first + std::prev(first)->second.size > address)) {
    --first;
  }
  if ((first == mappings_.end()) || (first->first >= end)) {
    return;
  }
  space_.unmap(address, size);
  std::vector<std::pair<uint64_t, Mapping>> kept;
  while ((first != mappings_.end()) && (first->first < end)) {
    auto start = first->first;
    auto mapping = std::move(first->second);
    first = mappings_.erase(first);
    if (start < address) {
      kept.push_back({start, {address - start, mapping.offset, mapping.memory}});
    }
    if (start + mapping.size > end) {
      kept.push_back(
          {end, {start + mapping.size - end, mapping.offset + (end - start), mapping.memory}});
    }
  }
  for (auto &[start, mapping] : kept) {
    mappings_[start] = std::move(mapping);
  }
}

std::shared_ptr<Entered> ClientSpace::enter() {
  auto slot = gpu_.mmu().enter(space_);
  return slot ? std::make_shared<Entered>(gpu_.mmu(), space_, *slot) : nullptr;
}

TimeBuffer::TimeBuffer(Gpu &gpu, std::shared_ptr<Buffer> memory, uint64_t offset, uint64_t size)
    : gpu_(gpu), memory_(std::move(memory)), size_(size) {
  auto address = gpu.timeRanges().take(size, kPage);
  if (!address) {
    base::raise(SystemCallError::kNoMemory);
  }
  address_ = *address;
  if (!gpu.mmu().shared().map(address_, *memory_, offset, size, protection::kFirmwareShared)) {
    gpu.timeRanges().add(address_, size);
    base::raise(SystemCallError::kNoMemory);
  }
}

TimeBuffer::~TimeBuffer() {
  gpu_.mmu().shared().unmap(address_, size_);
  gpu_.timeRanges().add(address_, size_);
}

Queue::Queue(Gpu &gpu, std::shared_ptr<ClientSpace> space, uint32_t priority, uint64_t shaders)
    : gpu_(gpu), space_(std::move(space)), shaders_(shaders), number_(gpu.nextQueue()),
      context_(gpu.heaps().shared.allocate(sizeof(firmware::GpuContext))),
      notifiers_(gpu.heaps().shared.allocate(sizeof(firmware::NotifierList))),
      threshold_(gpu.heaps().shared.allocate(sizeof(uint64_t))),
      notifier_(gpu.heaps().own.allocate(sizeof(firmware::Notifier))),
      tiler_(gpu, space_->gpuHeap(), space_->sharedHeap()),
      queues_{{{gpu, firmware::Pipe::kVertex, priority, number_, context_.address(),
                notifiers_.address()},
               {gpu, firmware::Pipe::kFragment, priority, number_, context_.address(),
                notifiers_.address()},
               {gpu, firmware::Pipe::kCompute, priority, number_, context_.address(),
                notifiers_.address()}}} {
  auto &context = context_.as<firmware::GpuContext>();
  context.unknown0 = 0xff;
  context.unknown1 = 0xff;
  context.unknown5 = 1;
  context.unknown1E = 0xff;
  context.unknown23 = 2;

  notifiers_.as<firmware::NotifierList>().listHead.next = notifiers_.address();

  auto &notifier = notifier_.as<firmware::Notifier>();
  notifier.threshold = threshold_.address();
  notifier.generation = number_;
  notifier.unknown10 = 0x50;
  std::fill(std::begin(notifier.state.unknownBuffer), std::end(notifier.state.unknownBuffer), 0xff);
}

// Everything is looked at before any of it is used.
int Queue::check(std::span<const uint8_t> commands, const TimeBuffers &times, size_t &renders,
                 size_t &computes) {
  Reader reader(commands);
  renders = 0;
  computes = 0;
  while (!reader.done()) {
    drm_asahi_cmd_header header{};
    if (!reader.next(header)) {
      return -EINVAL;
    }
    if (((header.vdm_barrier != DRM_ASAHI_BARRIER_NONE) && (header.vdm_barrier > renders)) ||
        ((header.cdm_barrier != DRM_ASAHI_BARRIER_NONE) && (header.cdm_barrier > computes))) {
      return -EINVAL;
    }
    switch (header.cmd_type) {
    case DRM_ASAHI_CMD_RENDER: {
      auto render = reader.command<drm_asahi_cmd_render>();
      constexpr uint32_t kFlags =
          DRM_ASAHI_RENDER_VERTEX_SCRATCH | DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES |
          DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING | DRM_ASAHI_RENDER_DBIAS_IS_INT;
      if (!reader.known<drm_asahi_cmd_render>() || (render.flags & ~kFlags) || !tile(render, 1) ||
          !valid(render.ts_vtx, times) || !valid(render.ts_frag, times)) {
        return -EINVAL;
      }
      ++renders;
      break;
    }
    case DRM_ASAHI_CMD_COMPUTE: {
      auto compute = reader.command<drm_asahi_cmd_compute>();
      if (!reader.known<drm_asahi_cmd_compute>() || compute.flags || !valid(compute.ts, times)) {
        return -EINVAL;
      }
      ++computes;
      break;
    }
    case DRM_ASAHI_SET_VERTEX_ATTACHMENTS:
    case DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS:
    case DRM_ASAHI_SET_COMPUTE_ATTACHMENTS:
      if ((reader.body().size() % sizeof(drm_asahi_attachment)) ||
          (reader.body().size() / sizeof(drm_asahi_attachment) >
           std::size(firmware::Attachments{}.list))) {
        return -EINVAL;
      }
      break;
    default:
      return -EINVAL;
    }
  }
  return (renders + computes && (renders + computes <= kMostJobs)) ? 0 : -EINVAL;
}

// A render is a job and a wait for its other half on the fragment queue, and a job, two waits for
// others' and the buffer's binding on the vertex queue; a dispatch is a job and two waits.
bool Queue::ready(size_t renders, size_t computes) {
  auto &[vertex, fragment, compute] = queues_;
  if (gpu_.ready() &&
      (!renders || (vertex.ready(renders * 4, renders) && fragment.ready(renders * 2, renders) &&
                    tiler_.ready())) &&
      (!computes || compute.ready(computes * 3, computes))) {
    return true;
  }
  for (auto &queue : queues_) {
    queue.relax();
  }
  tiler_.relax();
  return false;
}

base::Async<int> Queue::submit(std::span<const uint8_t> commands, const TimeBuffers &times,
                               std::function<void(Outcome)> finished) {
  size_t renders = 0;
  size_t computes = 0;
  if (auto error = check(commands, times, renders, computes)) {
    co_return error;
  }
  if (!co_await gpu_.tidy()) {
    co_return -EIO;
  }
  std::shared_ptr<Entered> entered;
  while (!(entered = space_->enter()) || !ready(renders, computes)) {
    entered.reset();
    if (!gpu_.working() || !co_await gpu_.untilChanged()) {
      co_return -EIO;
    }
  }
  if (!gpu_.working()) {
    co_return -EIO;
  }

  auto submission = std::make_shared<Submission>();
  submission->space = std::move(entered);
  submission->finished = [gpu = &gpu_, finished = std::move(finished)](Outcome outcome) {
    gpu->end();
    finished(outcome);
  };
  try {
    Submitting submitting{.submission = submission, .times = times};
    if (renders) {
      submitting.vertex.emplace(queues_[static_cast<size_t>(firmware::Pipe::kVertex)]);
      submitting.fragment.emplace(queues_[static_cast<size_t>(firmware::Pipe::kFragment)]);
    }
    if (computes) {
      submitting.compute.emplace(queues_[static_cast<size_t>(firmware::Pipe::kCompute)]);
    }
    build(commands, submitting);

    auto &threshold = threshold_.as<uint64_t>();
    store(threshold, threshold + 2 * renders + computes);
    gpu_.begin();
    for (auto *batch : {&submitting.fragment, &submitting.vertex, &submitting.compute}) {
      if (*batch) {
        (*batch)->run();
      }
    }
  } catch (const std::exception &) {
    co_return -ENOMEM;
  }
  co_return 0;
}

void Queue::build(std::span<const uint8_t> commands, Submitting &submitting) {
  // What a command may wait for: everything submitted before, and each of the submission's so far.
  std::vector<std::optional<Point>> renders{
      queues_[static_cast<size_t>(firmware::Pipe::kFragment)].unfinished()};
  std::vector<std::optional<Point>> computes{
      queues_[static_cast<size_t>(firmware::Pipe::kCompute)].unfinished()};

  size_t count = 0;
  size_t lastRender = 0;
  size_t lastCompute = 0;
  drm_asahi_cmd_header header{};
  for (Reader reader(commands); !reader.done();) {
    reader.next(header);
    ++count;
    if (header.cmd_type == DRM_ASAHI_CMD_RENDER) {
      lastRender = count;
    } else if (header.cmd_type == DRM_ASAHI_CMD_COMPUTE) {
      lastCompute = count;
    }
  }

  count = 0;
  for (Reader reader(commands); !reader.done();) {
    reader.next(header);
    ++count;
    auto isRender = header.cmd_type == DRM_ASAHI_CMD_RENDER;
    if (isRender || (header.cmd_type == DRM_ASAHI_CMD_COMPUTE)) {
      auto &batch = isRender ? *submitting.vertex : *submitting.compute;
      if ((header.vdm_barrier != DRM_ASAHI_BARRIER_NONE) && renders[header.vdm_barrier]) {
        wait(gpu_, batch, *renders[header.vdm_barrier], false);
      }
      if ((header.cdm_barrier != DRM_ASAHI_BARRIER_NONE) && computes[header.cdm_barrier]) {
        wait(gpu_, batch, *computes[header.cdm_barrier], false);
      }
    }
    switch (header.cmd_type) {
    case DRM_ASAHI_CMD_RENDER:
      render(reader.command<drm_asahi_cmd_render>(), submitting, count == lastRender);
      renders.push_back(submitting.fragment->last());
      break;
    case DRM_ASAHI_CMD_COMPUTE:
      compute(reader.command<drm_asahi_cmd_compute>(), submitting, count == lastCompute);
      computes.push_back(submitting.compute->last());
      break;
    case DRM_ASAHI_SET_VERTEX_ATTACHMENTS:
      submitting.vertexAttachments = attachments(reader.body());
      break;
    case DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS:
      submitting.fragmentAttachments = attachments(reader.body());
      break;
    default:
      submitting.computeAttachments = attachments(reader.body());
      break;
    }
  }
}

base::Async<bool> Queue::close() {
  while (!std::all_of(queues_.begin(), queues_.end(),
                      [](const WorkQueue &queue) { return queue.idle(); })) {
    if (!gpu_.working() || !co_await gpu_.untilChanged()) {
      break;
    }
  }
  co_return co_await gpu_.forget(context_);
}
} // namespace desktop::apple_gpu
