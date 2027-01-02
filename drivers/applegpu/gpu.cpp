/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An Apple GPU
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
#include "gpu.h"

#include <algorithm>
#include <base/error.h>
#include <base/log.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <iterator>
#include <utility>

namespace desktop::apple_gpu {
namespace {
// Registers of the processor the firmware runs on.
constexpr size_t kProcessorControl = 0x44;
constexpr uint32_t kProcessorRun = 1u << 4;

// Registers of the GPU.
constexpr size_t kFaultInfo = 0x17030;
constexpr size_t kCoreMask0 = 0xd01500;
constexpr size_t kCoreMask1 = 0xd01514;
constexpr size_t kVersion = 0xd04000;
constexpr size_t kCounts0 = 0xd04010;
constexpr size_t kCounts1 = 0xd04014;
constexpr size_t kClusters = 0xd0401c;
constexpr size_t kRegistersSize = 0x1000000;

// The M1 Pro's, among those of its generation.
constexpr uint32_t kFirstGeneration = 4;
constexpr uint32_t kPro = 3;
constexpr uint32_t kChip = 0x6000;

// Where things are in the part of the upper half that is the driver's.
constexpr uint64_t kPrivateStart = kUpperStart;
constexpr uint64_t kGpuReadStart = 0xffffffa600000000;
constexpr uint64_t kSharedStart = 0xffffffa800000000;
constexpr uint64_t kSharedReadStart = 0xffffffaa00000000;
constexpr uint64_t kSharedReadEnd = 0xffffffac00000000;
constexpr uint64_t kLogStart = 0xffffffae00000000;
constexpr uint64_t kLogEnd = 0xffffffae10000000;
constexpr uint64_t kTimesStart = kLogEnd; // as the boot loader's tables have it
constexpr uint64_t kTimesSize = 0x4000000;
constexpr uint64_t kBufferControlUpper = 0xffffffaeffff0000;
constexpr uint64_t kRegistersStart = 0xffffffaf00000000;

// And in the firmware's own lower half.
constexpr uint64_t kBufferControlLower = 0x2000000000;

// The registers the firmware works, by their place in its list. Those of the memory caches come
// once for each of the four.
struct RegisterRange {
  size_t index;
  uint64_t physical;
  uint32_t size;
  bool writable;
  uint32_t count = 1;
  uint64_t stride = 0;
};
constexpr RegisterRange kRegisterRanges[] = {
    {0, 0x404d00000, 0x1c000, true},
    {1, 0x20e100000, 0x4000, false}, // the interrupt controller's clock
    {2, 0x28e104000, 0x4000, true},  // its software interrupts
    {3, 0x404000000, 0x20000, true}, // the GPU
    {7, 0x28e494000, 0x4000, false}, // temperatures
    {9, 0x404d80000, 0x8000, true},  // and those of the GPU
    {10, 0x204d61000, 0x1000, true},
    {11, 0x200000000, 0xd8000, true, 4, 0x1000000}, // the memory caches
    {14, 0x2643c4000, 0x1000, true},                // what says the GPU is idle
    {18, 0x28e3d0000, 0x1000, true},
    {19, 0x28e3c0000, 0x2000, false},
};

// The part of an address a coprocessor's messages have room for.
constexpr uint64_t kMessageAddress = (uint64_t{1} << 44) - 1;

constexpr uint32_t kCapacity = 0x100;
constexpr uint32_t kTraceCapacity = 0x200;

constexpr auto kPatience = std::chrono::seconds(1);
constexpr auto kLook = std::chrono::milliseconds(1);

// How long the firmware may take to stop the GPU once it has said there was a fault.
constexpr auto kStopPatience = std::chrono::milliseconds(100);

// How much of ended jobs is set aside before the firmware is asked to drop its cache, and how much
// before submissions wait for it.
constexpr size_t kAside = 4u << 20;
constexpr size_t kAsidePieces = 1024;
constexpr size_t kMostAside = 4 * kAside;
constexpr size_t kMostAsidePieces = 4 * kAsidePieces;

uint32_t read32(const drivers::Registers &registers, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(registers.base() + offset);
}
} // namespace

Heaps::Heaps(base::DeviceRef device, AddressSpace &space)
    : own(device, space, kPrivateStart, kGpuReadStart, protection::kFirmware, 1u << 20),
      gpuRead(device, space, kGpuReadStart, kSharedStart, protection::kFirmwareGpuRead, 1u << 20),
      shared(device, space, kSharedStart, kSharedReadStart, protection::kFirmwareShared, 1u << 20),
      sharedRead(device, space, kSharedReadStart, kSharedReadEnd, protection::kFirmwareSharedRead,
                 64u << 10),
      logs(device, space, kLogStart, kLogEnd, protection::kFirmwareShared, 64u << 10) {}

struct Gpu::Channels {
  explicit Channels(Heaps &heaps)
      : control(heaps.shared, heaps.own, kCapacity), flushes(heaps.shared, heaps.shared, kCapacity),
        events(heaps.shared, kCapacity), log(heaps.shared, kCapacity),
        trace(heaps.shared, kTraceCapacity), statistics(heaps.shared, kCapacity),
        logTexts(
            heaps.shared.allocate(firmware::kLogLevels * kCapacity * sizeof(firmware::LogText))) {
    for (size_t i = 0; i < firmware::kPriorities * firmware::kPipes; ++i) {
      pipes.emplace_back(heaps.shared, heaps.own, kCapacity);
    }
  }

  Sender<firmware::ControlMessage> control;
  Sender<firmware::FlushMessage, firmware::FlushState> flushes;
  std::vector<Sender<firmware::RunQueue>> pipes; // each priority's, in turn
  Receiver<firmware::EventMessage> events;
  Receiver<firmware::LogEntry, firmware::kLogLevels> log;
  Receiver<firmware::TraceEntry> trace;
  Receiver<firmware::StatisticMessage> statistics;
  Block logTexts;
};

std::string Fault::describe() const {
  constexpr const char *kReasons[] = {"nothing is mapped", "it was not accessed before",
                                      "it may only write", "it may only read", "it may do neither"};
  char text[160];
  std::snprintf(text, sizeof(text), "unit %02x could not %s %llx in address space %u: %s", unit,
                read ? "read" : "write", static_cast<unsigned long long>(address), slot,
                (reason < std::size(kReasons)) ? kReasons[reason]
                                               : "for a reason it does not give");
  return text;
}

Gpu::Gpu(base::Executor &executor, base::DeviceRef device, Parts parts, drivers::Companion mailbox)
    : executor_(executor), device_(device), parts_(std::move(parts)),
      coprocessor_(executor, parts_.name, std::move(mailbox), host()) {
  coprocessor_.onFailure([this] { fail(coprocessor_.failure()); });
}

Gpu::~Gpu() = default;

rtkit::Host Gpu::host() {
  rtkit::Host host;
  host.allocate = [this](size_t size) -> std::optional<uint64_t> {
    try {
      kept_.push_back(heaps_->logs.allocate(size, kPage));
    } catch (const std::exception &) {
      return std::nullopt;
    }
    return kept_.back().address() & kMessageAddress;
  };
  host.find = [this](uint64_t address, size_t size)->const volatile uint8_t * {
    for (const auto &block : kept_) {
      auto start = block.address() & kMessageAddress;
      if ((address >= start) && (address - start <= block.size()) &&
          (size <= block.size() - (address - start))) {
        return block.bytes() + (address - start);
      }
    }
    return nullptr;
  };
  host.log = [this](const std::string &line) {
    base::logDebug("%s: %s", parts_.name.c_str(), line.c_str());
  };
  return host;
}

void Gpu::fail(std::string why) {
  if (!failure_.empty()) {
    return;
  }
  failure_ = std::move(why);
  base::logError("%s: %s.", parts_.name.c_str(), failure_.c_str());
  if (stamps_) {
    for (uint32_t slot = 0; slot < firmware::kEventSlots; ++slot) {
      if (auto *queue = stamps_->owner(slot)) {
        queue->abandon(Outcome::kLost);
      }
    }
  }
  changed_.notify();
  if (failed_) {
    failed_();
  }
}

bool Gpu::identify() {
  if (parts_.registers.size() < kRegistersSize) {
    failure_ = "its registers are not all there";
    return false;
  }
  const auto &registers = parts_.registers;
  auto counts0 = read32(registers, kCounts0);
  auto counts1 = read32(registers, kCounts1);
  identity_.version = read32(registers, kVersion);
  identity_.generation = ((identity_.version >> 24) & 0xff) + 9;
  identity_.revision = (identity_.version >> 8) & 0xff;
  identity_.clusters = (read32(registers, kClusters) >> 12) & 0xff;
  identity_.coresPerCluster = counts0 & 0xff;
  identity_.geometryPipes = (counts1 >> 16) & 0xff;
  identity_.coreMask = {read32(registers, kCoreMask0), read32(registers, kCoreMask1)};
  for (auto mask : identity_.coreMask) {
    identity_.cores += static_cast<uint32_t>(std::popcount(mask));
  }
  constexpr uint32_t kMostClusters = 2;
  constexpr uint32_t kMostCores = 8;
  if ((((identity_.version >> 24) & 0xff) != kFirstGeneration) ||
      (((identity_.version >> 16) & 0xff) != kPro) || !identity_.cores ||
      (identity_.clusters > kMostClusters) || (identity_.coresPerCluster > kMostCores)) {
    char text[64];
    std::snprintf(text, sizeof(text), "it is not one this knows (%08x, %u by %u)",
                  identity_.version, identity_.clusters, identity_.coresPerCluster);
    failure_ = text;
    return false;
  }
  return true;
}

base::Async<bool> Gpu::start() {
  if (!identify()) {
    co_return false;
  }
  if ((parts_.powerTable.size() != firmware::kPowerTableSize) ||
      (parts_.machineTable.size() != sizeof(firmware::MachineTable)) ||
      (parts_.globals.size() != sizeof(firmware::Globals))) {
    failure_ = "the boot loader's tables for it are not the size this knows";
    co_return false;
  }

  auto &control =
      *reinterpret_cast<volatile uint32_t *>(parts_.processor.base() + kProcessorControl);
  control = control | kProcessorRun;

  mmu_ = std::make_unique<Mmu>(device_, std::move(parts_.regions));
  if (!co_await mmu_->start(executor_)) {
    failure_ = mmu_->failure();
    co_return false;
  }
  prepare();

  // The firmware finds the first message once it has been told where everything is.
  auto first = channels_->control.put({.kind = firmware::Control::kInitialize, .bytes = {}});
  if (!co_await coprocessor_.start()) {
    failure_ = coprocessor_.failure();
    co_return false;
  }
  if (!coprocessor_.open(firmware::kControlEndpoint,
                         [this](uint64_t message) { received(message); }) ||
      !coprocessor_.open(firmware::kDoorbellEndpoint, [this](uint64_t message) {
        base::logWarning("%s rang a doorbell of its own (%llx).", parts_.name.c_str(),
                         static_cast<unsigned long long>(message));
      })) {
    failure_ = "its firmware does not run a GPU";
    co_return false;
  }
  coprocessor_.send(firmware::kControlEndpoint,
                    firmware::kMessageStart | (start_.address() & firmware::kMessageStartMask));
  ring(firmware::kDoorbellControl);
  ring(firmware::kDoorbellKick);

  if (!co_await until([&] { return channels_->control.taken() >= first; })) {
    failure_ = failure_.empty() ? "its firmware did not start" : failure_;
    co_return false;
  }
  started_ = true;
  co_return true;
}

Block Gpu::table(const std::vector<uint8_t> &from) {
  auto block = heaps_->own.allocate(from.size());
  std::memcpy(block.bytes(), from.data(), from.size());
  return block;
}

// Writes down for the firmware where everything is.
void Gpu::prepare() {
  auto &space = mmu_->shared();
  heaps_ = std::make_unique<Heaps>(device_, space);
  channels_ = std::make_unique<Channels>(*heaps_);
  stamps_ = std::make_unique<Stamps>(heaps_->shared, heaps_->own);
  timeRanges_.add(kTimesStart, kTimesSize);

  auto keep = [this](Heap &heap, size_t size) {
    kept_.push_back(heap.allocate(size));
    return kept_.back().address();
  };

  auto machine = table(parts_.machineTable);
  auto &machineTable = machine.as<firmware::MachineTable>();
  machineTable.spaces = mmu_->spaces();
  machineTable.chip = kChip;
  mapRegisters(machineTable);

  auto fragment = heaps_->own.allocate(sizeof(firmware::FragmentStatistics));
  fragment.as<firmware::FragmentStatistics>().currentStamp = -1;
  fragment.as<firmware::FragmentStatistics>().unknownSlot = -1;

  bufferControl_ = std::make_unique<Buffer>(device_, kPage);
  if (!mmu_->firmware().map(kBufferControlLower, *bufferControl_, 0, kPage, protection::kGpu) ||
      !space.map(kBufferControlUpper, *bufferControl_, 0, kPage, protection::kFirmwareShared)) {
    base::raise(SystemCallError::kNoMemory);
  }

  runtime_ = heaps_->own.allocate(sizeof(firmware::Runtime));
  auto &runtime = runtime_.as<firmware::Runtime>();
  for (size_t priority = 0; priority < firmware::kPriorities; ++priority) {
    for (size_t pipe = 0; pipe < firmware::kPipes; ++pipe) {
      runtime.pipes[priority][pipe] = channels_->pipes[priority * firmware::kPipes + pipe].where();
    }
  }
  runtime.control = channels_->control.where();
  runtime.events = channels_->events.where();
  runtime.log = channels_->log.where();
  runtime.trace = channels_->trace.where();
  runtime.statistics = channels_->statistics.where();
  runtime.vertexStatistics = keep(heaps_->own, firmware::kVertexStatistics);
  runtime.fragmentStatistics = fragment.address();
  runtime.computeStatistics = keep(heaps_->own, firmware::kComputeStatistics);
  kept_.push_back(table(parts_.powerTable));
  runtime.powerTable = kept_.back().address();
  runtime.unknown190 = keep(heaps_->own, 0x80);
  runtime.unknown198 = keep(heaps_->own, 0xc0);
  runtime.machineTable = machine.address();
  runtime.machineTableAgain = machine.address();
  runtime.logTexts = channels_->logTexts.address();
  runtime.unknown1B8 = keep(heaps_->own, 0x1000);
  runtime.unknown1C0 = keep(heaps_->own, 0x300);
  runtime.unknown1C8 = keep(heaps_->own, 0x1000);
  runtime.bufferControlForGpu = kBufferControlLower;
  runtime.bufferControl = kBufferControlUpper;
  runtime.unknown6B38 = 0xff;
  kept_.push_back(std::move(machine));
  kept_.push_back(std::move(fragment));

  globals_ = table(parts_.globals);
  status_ = heaps_->shared.allocate(sizeof(firmware::Status));
  status_.as<firmware::Status>().flushes = channels_->flushes.where();

  start_ = heaps_->own.allocate(sizeof(firmware::Start));
  auto &start = start_.as<firmware::Start>();
  std::copy(std::begin(firmware::kVersion), std::end(firmware::kVersion), start.version);
  start.unknown8 = keep(heaps_->sharedRead, 0x4000);
  start.runtime = runtime_.address();
  start.globals = globals_.address();
  start.status = status_.address();
  start.pageSize = kPage;
  start.pageShift = 14;
  start.levels = 3;
  constexpr uint64_t kPhysical = uint64_t{1} << 42;
  constexpr std::pair<uint8_t, uint16_t> kLevels[] = {{36, 8}, {25, 2048}, {14, 2048}};
  for (size_t i = 0; i < std::size(kLevels); ++i) {
    auto [shift, entries] = kLevels[i];
    start.level[i] = {.unknown0 = 8,
                      .unknown1 = 14,
                      .unknown2 = 14,
                      .shift = shift,
                      .entries = entries,
                      .unknown6 = 0x4000,
                      .unknown8 = 1,
                      .addressMask = (kPhysical - 1) & ~(kPage - 1),
                      .indexMask = uint64_t{entries - 1u} << shift};
  }
  start.hostMapped = 1;
  sync();
}

void Gpu::mapRegisters(firmware::MachineTable &table) {
  auto at = kRegistersStart;
  for (const auto &range : kRegisterRanges) {
    auto within = range.physical % kPage;
    auto extent = wholePages(within + range.size);
    table.registers[range.index] = {.physical = range.physical,
                                    .address = at + within,
                                    .size = range.size * range.count,
                                    .elementSize = range.size,
                                    .writable = range.writable};
    for (uint32_t i = 0; i < range.count; ++i) {
      if (!mmu_->shared().mapRegisters(at, range.physical - within + i * range.stride, extent,
                                       range.writable ? protection::kRegisters
                                                      : protection::kRegistersRead)) {
        base::raise(SystemCallError::kNoMemory);
      }
      at += extent;
    }
    at += kPage;
  }
}

void Gpu::ring(uint64_t which) {
  coprocessor_.send(firmware::kDoorbellEndpoint, firmware::kDoorbell | which);
}

base::Async<bool> Gpu::until(std::function<bool()> reached) {
  auto timer = base::Timer::create();
  for (std::chrono::nanoseconds waited{}; !reached(); waited += kLook) {
    if (!failure_.empty() || (waited >= kPatience)) {
      co_return false;
    }
    timer.setAfter(kLook);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Async<bool> Gpu::ask(const firmware::ControlMessage &message) {
  auto copy = message;
  std::optional<uint64_t> number;
  if (!co_await until([&] {
        number = channels_->control.put(copy);
        return number.has_value();
      })) {
    co_return false;
  }
  ring(firmware::kDoorbellControl);
  co_return co_await until([&] { return channels_->control.taken() >= *number; });
}

// Counted at the start of each kind's statistics, but for the dispatches'.
uint64_t Gpu::statistics(firmware::Pipe pipe) const {
  const auto &runtime = runtime_.as<firmware::Runtime>();
  constexpr uint64_t kVertexCounts = 4;
  constexpr uint64_t kFragmentCounts = 8;
  switch (pipe) {
  case firmware::Pipe::kVertex:
    return runtime.vertexStatistics + kVertexCounts;
  case firmware::Pipe::kFragment:
    return runtime.fragmentStatistics + kFragmentCounts;
  default:
    return runtime.computeStatistics;
  }
}

bool Gpu::softFaults() const {
  return globals_.as<firmware::Globals>().faultControl == firmware::kSoftFaults;
}

bool Gpu::ready() const {
  return std::all_of(channels_->pipes.begin(), channels_->pipes.end(),
                     [](const auto &pipe) { return pipe.room(); });
}

void Gpu::run(uint32_t priority, const firmware::RunQueue &message) {
  auto pipe = static_cast<uint32_t>(message.pipe);
  (void)channels_->pipes[priority * firmware::kPipes + pipe].put(message);
  ring(firmware::pipeDoorbell(pipe, priority));
}

void Gpu::begin() {
  __atomic_fetch_add(&globals_.as<firmware::Globals>().pendingSubmissions, 1, __ATOMIC_ACQ_REL);
  ring(firmware::kDoorbellKick);
}

void Gpu::end() {
  __atomic_fetch_sub(&globals_.as<firmware::Globals>().pendingSubmissions, 1, __ATOMIC_ACQ_REL);
}

base::Async<bool> Gpu::untilChanged() {
  if (ready()) {
    co_await changed_;
  } else {
    // Nothing says that the firmware took a message.
    auto timer = base::Timer::create();
    timer.setAfter(kLook);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return working();
}

base::Async<bool> Gpu::flush(firmware::ControlMessage message) {
  auto held = co_await flushing_.lock();
  auto own = heaps_->own.mark();
  auto gpuRead = heaps_->gpuRead.mark();
  if (!working()) {
    co_return false;
  }
  if (!co_await ask(message)) {
    fail("its firmware does not answer");
    co_return false;
  }
  heaps_->own.reuse(own);
  heaps_->gpuRead.reuse(gpuRead);
  co_return true;
}

// A context that is none leaves only the cache to drop.
base::Async<bool> Gpu::tidy() {
  auto over = [this](size_t size, size_t pieces) {
    return std::max(heaps_->own.aside(), heaps_->gpuRead.aside()) > size ||
           std::max(heaps_->own.mark(), heaps_->gpuRead.mark()) > pieces;
  };
  if (over(kMostAside, kMostAsidePieces)) {
    co_return co_await flush(firmware::dropCache());
  }
  if (over(kAside, kAsidePieces) && !flushAsked_) {
    flushAsked_ = true;
    executor_.spawn(flushLater());
  }
  co_return working();
}

base::Task Gpu::flushLater() {
  (void)co_await flush(firmware::dropCache());
  flushAsked_ = false;
}

base::Async<bool> Gpu::forget(const Block &block) {
  const auto &context = block.as<firmware::GpuContext>();
  firmware::ControlMessage message{.kind = firmware::Control::kDestroyContext, .bytes = {}};
  message.destroy = {.unknown4 = 0,
                     .byte23 = context.unknown23,
                     .unknownC = {},
                     .unknown10 = {},
                     .byte0 = context.unknown0,
                     .byte1 = context.unknown1,
                     .byte4 = context.unknown4,
                     .context = block.address()};
  co_return co_await flush(message);
}

void Gpu::received(uint64_t message) {
  if (message != firmware::kMessageReceived) {
    base::logWarning("%s sent %llx, which means nothing here.", parts_.name.c_str(),
                     static_cast<unsigned long long>(message));
    return;
  }
  readLog();
  // Taken only so that the rings do not fill.
  while (channels_->trace.take()) {
  }
  while (channels_->statistics.take()) {
  }
  readEvents();
  changed_.notify();
}

void Gpu::readLog() {
  constexpr size_t kWarning = 3;
  for (size_t level = 0; level < firmware::kLogLevels; ++level) {
    while (auto entry = channels_->log.take(level)) {
      if ((entry->kind != firmware::kLogEntry) || (entry->index >= kCapacity)) {
        continue;
      }
      auto text = channels_->logTexts.as<firmware::LogText>(
          (level * kCapacity + static_cast<size_t>(entry->index)) * sizeof(firmware::LogText));
      if (text.kind != firmware::kLogText) {
        continue;
      }
      auto length = static_cast<int>(strnlen(text.text, sizeof(text.text)));
      if (level >= kWarning) {
        base::logWarning("%s: %.*s", parts_.name.c_str(), length, text.text);
      } else {
        base::logDebug("%s: %.*s", parts_.name.c_str(), length, text.text);
      }
    }
  }
}

void Gpu::readEvents() {
  while (auto event = channels_->events.take()) {
    switch (event->kind) {
    case firmware::Event::kCompleted:
      for (uint32_t slot = 0; slot < firmware::kEventSlots; ++slot) {
        if (event->completed.slots[slot / 32] & (1u << (slot % 32))) {
          if (auto *queue = stamps_->owner(slot)) {
            queue->advance();
          }
        }
      }
      break;
    case firmware::Event::kFault:
      stopped(std::nullopt, Outcome::kFault);
      break;
    case firmware::Event::kTimeout: {
      auto slot = event->timeout.eventSlot;
      stopped((slot < 0) ? std::nullopt : std::optional{static_cast<uint32_t>(slot)},
              Outcome::kTimeout);
      break;
    }
    case firmware::Event::kGrow:
      grow(event->grow.spaceSlot, event->grow.bufferSlot, event->grow.counter);
      break;
    case firmware::Event::kQueueError: {
      const auto &error = event->queueError;
      base::logError("%s: a queue stopped with error %u.", parts_.name.c_str(), error.error);
      if (auto *queue = stamps_->owner(error.eventSlot)) {
        queue->spoil(error.eventValue, [](const Work &) { return Outcome::kFault; });
        executor_.spawn(recover(queue->pipe(), queue->address(), error.eventValue));
      }
      break;
    }
    default:
      base::logWarning("%s: event %u.", parts_.name.c_str(), static_cast<uint32_t>(event->kind));
      break;
    }
  }
}

// The firmware has written down the jobs that are not to go on. `slot` is the stamp of the one it
// says is to blame, if it says.
void Gpu::stopped(std::optional<uint32_t> slot, Outcome outcome) {
  auto reached = fault();
  base::logError("%s: a job could not finish: %s.", parts_.name.c_str(),
                 reached ? reached->describe().c_str() : "the GPU does not say why");

  std::vector<firmware::Pending> ended;
  for (auto &pending : globals_.as<firmware::Globals>().pending) {
    firmware::Pending entry{load(pending.info), load(pending.value)};
    if (entry.valid()) {
      ended.push_back(entry);
      store<uint32_t>(pending.info, 0);
      store<uint32_t>(pending.value, 0);
    }
  }
  auto named = slot && std::any_of(ended.begin(), ended.end(),
                                   [&](const auto &entry) { return entry.eventSlot() == *slot; });
  for (const auto &entry : ended) {
    if (auto *queue = stamps_->owner(entry.eventSlot())) {
      queue->spoil(entry.value, [&](const Work &work) {
        if (reached) {
          return (work.submission->space->slot() == reached->slot) ? Outcome::kFault
                                                                   : Outcome::kKilled;
        }
        return (!named || (*slot == entry.eventSlot())) ? outcome : Outcome::kKilled;
      });
    }
  }
  executor_.spawn(resume());
}

// The firmware ends what was running and goes on to the next once it may.
base::Task Gpu::resume() {
  auto &status = status_.as<firmware::Status>();
  auto timer = base::Timer::create();
  for (std::chrono::nanoseconds waited{}; !load(status.halted); waited += kLook) {
    if (waited >= kStopPatience) {
      fail("it stopped and cannot be started again");
      co_return;
    }
    timer.setAfter(kLook);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  store<uint32_t>(status.halted, 0);
  sync();
  store<uint32_t>(status.resume, 1);
  sync();
}

base::Task Gpu::recover(firmware::Pipe pipe, uint64_t queue, uint32_t value) {
  firmware::ControlMessage message{.kind = firmware::Control::kRecover, .bytes = {}};
  message.recover = {.pipe = static_cast<uint32_t>(pipe), .queue = queue, .eventValue = value};
  if (!co_await ask(message)) {
    fail("its firmware does not answer");
  }
}

// The firmware draws a part of a scene to have memory back before it asks for this.
void Gpu::grow(uint32_t spaceSlot, uint32_t bufferSlot, uint32_t counter) {
  constexpr size_t kMore = 10;
  if (auto *tiler = tilerSlots_.owner(bufferSlot)) {
    try {
      tiler->grow(tiler->blocks() + kMore);
    } catch (const std::exception &) {
      base::logWarning("%s: no memory for a scene's tiles.", parts_.name.c_str());
    }
  }
  firmware::ControlMessage message{.kind = firmware::Control::kGrowDone, .bytes = {}};
  message.grow = {.unknown4 = 1,
                  .bufferSlot = bufferSlot,
                  .spaceSlot = spaceSlot,
                  .counter = counter,
                  .subpipe = 0,
                  .haltCount = load(status_.as<firmware::Status>().haltCount)};
  (void)channels_->control.put(message);
  ring(firmware::kDoorbellControl);
}

std::optional<Fault> Gpu::fault() const {
  auto info = *reinterpret_cast<const volatile uint64_t *>(parts_.registers.base() + kFaultInfo);
  if (!(info & 1)) {
    return std::nullopt;
  }
  return Fault{.address = (info >> 30) << 6,
               .slot = static_cast<uint32_t>((info >> 17) & 0x3f),
               .unit = static_cast<uint32_t>((info >> 9) & 0xff),
               .reason = static_cast<uint32_t>((info >> 1) & 7),
               .read = (info & (1u << 4)) != 0};
}
} // namespace desktop::apple_gpu
