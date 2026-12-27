/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Virtio sound driver
 *   Desktop Drivers
 **********************************************************/
#include <virtio/pci.h>
#include <virtio/queue.h>
#include <virtio/transport.h>

#include <algorithm>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

#include "../audio/input.h"
#include "protocol.h"
#include <array>
#include <base/timer.h>
#include <cstring>
#include <ctime>

namespace desktop::virtio_sound {
namespace {
constexpr size_t kPageSize = 4096;
constexpr size_t kSlots = 8;
constexpr uint32_t kMaxFrames = 1024;
constexpr size_t kSlotExtent = 64;
constexpr size_t kPayloadStride = kPageSize;
constexpr size_t kPayloadSize = kSlots * kPayloadStride;
// The private pool: four queues, the control page, events, the headers and statuses of the periods
// played, those of the periods recorded, and the memory a recording is written to.
constexpr size_t kPoolOffset = 6 * kPageSize;
constexpr size_t kInputOffset = 7 * kPageSize;
constexpr size_t kInputPayloadOffset = 8 * kPageSize;
constexpr size_t kDmaSize = kInputPayloadOffset + kPayloadSize;
// The queues, whose transfers take three descriptors each on the last two.
constexpr unsigned kControlQueue = 0, kEventQueue = 1, kOutputQueue = 2, kInputQueue = 3;
constexpr uint16_t queueSize(unsigned queue) { return queue >= kOutputQueue ? 64 : 8; }
// How long a recording may give nothing before it is given up on.
constexpr uint64_t kInputPatience = 2000000;
// How many times to release a stream for its buffers to come back. QEMU can carry a release out
// ahead of taking the buffers queued just before it, which it then returns at the next.
constexpr unsigned kReleases = 5;
// How often QEMU takes what is to be played, unless its audio backend is told otherwise.
constexpr uint32_t kTakesASecond = 100;
uint64_t now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return uint64_t(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
}
SystemCallError result(uint32_t status) {
  switch (status) {
  case kOk:
    return SystemCallError::kSuccess;
  case 0x8001:
    return SystemCallError::kInvalid;
  case 0x8002:
    return SystemCallError::kNoCall;
  default:
    return SystemCallError::kUnexpected;
  }
}
struct Completion {
  bool busy = false, done = false, canceled = false, leased = false;
  uint64_t lease = 0;
  uint16_t head = 0;
  uint32_t length = 0;
  uint64_t deadline = 0;
  std::coroutine_handle<> waiter;
};
struct BoundDevice : audio_input::Recorder {
  std::string name;

  // One of the two transports, used through the common interface. The bus is decided here and
  // nowhere else; everything below works the same either way.
  desktop::virtio::Transport *transport = nullptr;
  desktop::virtio::MmioTransport mmio;
  desktop::virtio::PciTransport pci;
  std::array<desktop::virtio::Queue, 4> queues;

  // The mapped windows a PCI function's capabilities named. Empty for an MMIO device, whose one
  // window is the one bind carried.
  std::vector<desktop::base::Pageset> regions;
  std::vector<desktop::base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  // The interrupt programming the device needs, and whether its bus uses message-signaled
  // interrupts. Stored rather than applied on arrival, since a device reset clears the MSI-X
  // capability, so programming must follow the reset.
  bool onPci = false;
  uint64_t messageAddress = 0;
  uint32_t messageData = 0;

  desktop::base::Pageset registers;
  desktop::base::Vmar registerMapping;
  // The kernel's record of the device, through which its message interrupt is allocated and
  // which holds its DMA pool.
  desktop::base::Device access;
  desktop::base::Interrupt interrupt;
  desktop::base::Pageset dma;
  desktop::base::Vmar dmaMapping;

  explicit BoundDevice(base::Executor &executor)
      : executor(executor), controls(executor), resumed(executor), ended(executor),
        input(executor, *this) {}
  base::Executor &executor;
  base::AsyncMutex controls;
  base::Timer timer;
  // Only PCM is exported. Rings, transfer headers and completion status stay in the private pool.
  base::Pageset payload;
  uint64_t payloadAddress = 0;
  uint64_t nextLease = 0;
  uint8_t *pool = nullptr;
  uint64_t address = 0;
  Completion control;
  std::array<Completion, kSlots> slots;
  uint32_t stream = 0;
  uint64_t rates = 0;
  uint8_t rate = 0;
  void *owner = nullptr;
  bool dead = false, prepared = false, running = false, accepting = false;

  // Between suspend and resume: the control lock is held, a submission waits in `resumed`, and
  // `resumeRunning` and `resumeRecording` say whether playback and the recording go on after
  // waking.
  bool suspended = false, resumeRunning = false, resumeRecording = false;
  std::optional<base::AsyncMutex::Guard> suspendHeld;
  base::Waiters resumed;
  // Told when the device fails and when a connection ends, which ends a wait for outputs to change:
  // the device's one output never does.
  base::Waiters ended;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;

  // The input stream, if the device has one. While `recording`, the device has every buffer of the
  // input queue but the one being taken; `inputHeads` says which of the queue's transfers each is.
  struct Recording {
    bool present = false, recording = false;
    uint32_t stream = 0, periodBytes = 0, rate = 0;
    uint64_t rates = 0;
    // When a period last arrived, and whether what the device still holds has to come back.
    uint64_t arrivedAt = 0;
    std::array<std::optional<uint16_t>, kSlots> heads;
  } capture;
  audio_input::InputDevice input;
  base::Async<SystemCallError> startRecording(const std::string &, uint32_t rate,
                                              uint32_t frames) override;
  base::Async<bool> stopRecording() override;
};
constexpr const char *kInputClass = "audio-input", *kInput = "microphone";
unsigned rateIndex(uint32_t rate) {
  return static_cast<unsigned>(std::find(std::begin(kRates), std::end(kRates), rate) - kRates);
}
// The one output: the stream the driver selected, which plays wherever the host sends it.
constexpr const char *kOutput = "speakers";
constexpr uint32_t kOutputsGeneration = 1;
void wake(BoundDevice &device, Completion &completion) {
  if (completion.waiter) {
    auto waiter = std::exchange(completion.waiter, {});
    device.executor.ready(waiter);
  }
}
// Revocation invalidates every duplicate and mapping before a session's memory is retired, and
// unmapping it lets the device's hold on it go; retained client handles cannot alias a new owner's
// allocation. Call only after RELEASE or reset has stopped device access to PCM.
void retirePayload(BoundDevice &device) {
  if (device.payload.valid()) {
    device.payload.revoke();
    try {
      device.access.unmap(device.payload);
    } catch (const std::exception &thrown) {
      base::logError("The payload could not be released: %s.", thrown.what());
    }
    device.payload = {};
  }
  device.payloadAddress = 0;
  for (auto &slot : device.slots) {
    slot.leased = false;
    slot.lease = 0;
  }
}
// Private DMA is retained for the bound device's lifetime. Reset stops device access before any
// pending coroutine can reuse its buffer. Transport reset, like the other virtio drivers, is
// synchronous.
void shutdown(BoundDevice &device) {
  if (device.dead)
    return;
  device.dead = true;
  device.accepting = device.running = device.prepared = device.capture.recording = false;
  device.transport->begin();
  device.transport->fail();
  retirePayload(device);
  device.interrupt = {};
  device.timer = {};
  device.control.canceled = true;
  wake(device, device.control);
  for (auto &slot : device.slots) {
    slot.canceled = true;
    wake(device, slot);
  }
  device.ended.notify();
  device.input.shutdown();
}
class Completed {
public:
  Completed(BoundDevice &device, Completion &completion)
      : device_(device), completion_(completion) {}
  bool await_ready() const { return completion_.done || completion_.canceled || device_.dead; }
  void await_suspend(std::coroutine_handle<> waiter) { completion_.waiter = waiter; }
  void await_resume() const {}

private:
  BoundDevice &device_;
  Completion &completion_;
};
// Gives the device buffer `index` of a recording to fill.
bool offerInput(BoundDevice &device, unsigned index) {
  auto &capture = device.capture;
  auto offset = kInputOffset + index * kSlotExtent;
  memcpy(device.pool + offset, &capture.stream, 4);
  virtio::Queue::Buffer buffers[] = {
      {device.address + offset, 4, false},
      {device.address + kInputPayloadOffset + index * kPayloadStride, capture.periodBytes, true},
      {device.address + offset + 8, sizeof(TransferStatus), true}};
  uint16_t head;
  if (!device.queues[kInputQueue].offer(buffers, 3, head))
    return false;
  capture.heads[index] = head;
  return true;
}
// A buffer the device filled, or gave back as the recording stopped. False if it is not one it had.
bool takeInput(BoundDevice &device, uint16_t head, uint32_t length) {
  auto &capture = device.capture;
  auto found = std::find(capture.heads.begin(), capture.heads.end(), head);
  if (found == capture.heads.end())
    return false;
  found->reset();
  if (!capture.recording)
    return true;
  auto index = static_cast<unsigned>(found - capture.heads.begin());
  auto status = reinterpret_cast<volatile TransferStatus *>(device.pool + kInputOffset +
                                                            index * kSlotExtent + 8)
                    ->status;
  auto period = uint64_t{capture.periodBytes / 4} * 1000000 / capture.rate;
  capture.arrivedAt = now();
  if (status == kOk && length == capture.periodBytes + sizeof(TransferStatus))
    device.input.deliver(device.pool + kInputPayloadOffset + index * kPayloadStride,
                         capture.arrivedAt - period);
  if (!offerInput(device, index))
    return false;
  device.transport->notify(kInputQueue);
  return true;
}
base::Task pump(BoundDevice &device) {
  while (!device.dead) {
    auto status = co_await base::Awaitable(device.executor, device.interrupt.handle());
    if (device.dead)
      co_return;
    if (status != SystemCallError::kSuccess) {
      shutdown(device);
      co_return;
    }
    auto raised = device.transport->interruptStatus();
    device.transport->acknowledgeInterrupt(raised);
    device.interrupt.acknowledge();
    if (raised & virtio::Transport::kInterruptConfigurationChanged) {
      shutdown(device);
      co_return;
    }
    for (unsigned queue = 0; queue < 4; ++queue) {
      uint16_t head;
      uint32_t length;
      while (device.queues[queue].take(head, length)) {
        if (queue == kInputQueue) {
          if (!takeInput(device, head, length)) {
            shutdown(device);
            co_return;
          }
          continue;
        }
        if (queue == kEventQueue) {
          // No stream event features are negotiated. Writable event buffers stay posted for jack
          // notifications, which nothing here acts on.
          if (length != sizeof(Event) || head >= 8) {
            shutdown(device);
            co_return;
          }
          uint16_t next;
          auto offset = 5 * kPageSize + head * sizeof(Event);
          if (!device.queues[kEventQueue].offer(device.address + offset, sizeof(Event), true,
                                                next) ||
              next != head) {
            shutdown(device);
            co_return;
          }
          device.transport->notify(kEventQueue);
          continue;
        }
        Completion *completion = nullptr;
        if (queue == kControlQueue && device.control.busy && device.control.head == head)
          completion = &device.control;
        if (queue == kOutputQueue) {
          for (auto &slot : device.slots) {
            if (slot.busy && slot.head == head && !slot.done) {
              completion = &slot;
              break;
            }
          }
        }
        if (!completion || completion->done) {
          shutdown(device);
          co_return;
        }
        completion->length = length;
        completion->done = true;
        wake(device, *completion);
        if (device.dead)
          co_return;
      }
    }
  }
}
base::Task abandonInput(BoundDevice &device);
base::Task watchdog(BoundDevice &device) {
  while (!device.dead) {
    device.timer.setAfter(std::chrono::microseconds(100000));
    auto status = co_await base::Awaitable(device.executor, device.timer.handle());
    if (device.dead)
      co_return;
    bool expired = status != SystemCallError::kSuccess;
    auto at = now();
    expired |= device.control.busy && !device.control.done && at >= device.control.deadline;
    // Prepared buffers may intentionally wait indefinitely before START. Running buffers have a
    // five-second deadline while playback is running.
    for (auto &slot : device.slots) {
      expired |= device.running && slot.busy && !slot.done && at >= slot.deadline;
    }
    if (expired) {
      base::logWarning("%s stopped making audio progress.", device.name.c_str());
      shutdown(device);
      co_return;
    }
    if (device.capture.recording && !device.suspended &&
        at - device.capture.arrivedAt >= kInputPatience)
      device.executor.spawn(abandonInput(device));
  }
}
// The caller holds controls across this await. One control request uses its own page, so PCM
// completions cannot overwrite its response. No stream-specific feature bits are enabled.
base::Async<SystemCallError> command(BoundDevice &device, const void *request, uint32_t size,
                                     uint32_t responseSize = 4) {
  if (device.dead)
    co_return SystemCallError::kCanceled;
  auto &completion = device.control;
  completion = {};
  auto offset = 4 * kPageSize;
  memcpy(device.pool + offset, request, size);
  memset(device.pool + offset + 256, 0xff, responseSize);
  virtio::Queue::Buffer buffers[] = {{device.address + offset, size, false},
                                     {device.address + offset + 256, responseSize, true}};
  if (!device.queues[kControlQueue].offer(buffers, 2, completion.head))
    co_return SystemCallError::kNotReady;
  completion.busy = true;
  completion.deadline = now() + 2000000;
  device.transport->notify(kControlQueue);
  co_await Completed(device, completion);
  completion.busy = false;
  if (device.dead)
    co_return SystemCallError::kCanceled;
  if (completion.length != responseSize) {
    shutdown(device);
    co_return SystemCallError::kUnexpected;
  }
  uint32_t code;
  memcpy(&code, device.pool + offset + 256, sizeof(code));
  co_return result(code);
}
base::Async<SystemCallError> commandStream(BoundDevice &device, uint32_t code, uint32_t stream) {
  Command request{code, stream};
  co_return co_await command(device, &request, sizeof(request));
}
base::Async<SystemCallError> command(BoundDevice &device, uint32_t code) {
  co_return co_await commandStream(device, code, device.stream);
}
// The first output stream that plays stereo signed 16-bit samples, which there must be, and the
// first input stream that records them, if there is one.
base::Async<bool> discover(BoundDevice &device) {
  auto count = device.transport->readConfiguration(4);
  if (!count || count > 128)
    co_return false;
  bool plays = false;
  for (uint32_t stream = 0; stream < count; ++stream) {
    Query query{kPcmInfo, stream, 1, sizeof(PcmInfo)};
    if (co_await command(device, &query, sizeof(query), 4 + sizeof(PcmInfo)) !=
        SystemCallError::kSuccess)
      co_return false;
    PcmInfo info;
    memcpy(&info, device.pool + 4 * kPageSize + 260, sizeof(info));
    auto rates = info.rates & ((uint64_t{1} << std::size(kRates)) - 1);
    if (info.channelsMin > 2 || info.channelsMax < 2 ||
        !(info.formats & (uint64_t{1} << kSigned16)) || !rates)
      continue;
    if (info.direction == kOutputDirection && !plays) {
      plays = true;
      device.stream = stream;
      device.rates = rates;
    } else if (info.direction == kInputDirection && !device.capture.present) {
      device.capture.present = true;
      device.capture.stream = stream;
      device.capture.rates = rates;
    }
  }
  if (device.capture.present) {
    audio_input::Limits limits{{}, 1, kMaxFrames};
    for (unsigned rate = 0; rate < std::size(kRates); ++rate)
      if (device.capture.rates & (uint64_t{1} << rate))
        limits.rates.push_back(kRates[rate]);
    device.input.describe(std::move(limits));
    device.input.publish({{kInput, "Microphone", "virtio-sound:" + device.name}});
  }
  co_return plays;
}
// Takes back the playback buffers the device has returned, and answers whether it has none left. A
// control completion can come before the interrupt pump reaches their queue.
bool collectOutput(BoundDevice &device) {
  uint16_t head;
  uint32_t length;
  while (!device.dead && device.queues[kOutputQueue].take(head, length)) {
    auto completed = std::ranges::find_if(device.slots, [&](const Completion &slot) {
      return slot.busy && !slot.done && slot.head == head;
    });
    if (completed == device.slots.end()) {
      shutdown(device);
      return false;
    }
    completed->done = true;
    completed->length = length;
    wake(device, *completed);
  }
  return std::ranges::none_of(device.slots,
                              [](const Completion &slot) { return slot.busy && !slot.done; });
}

// Caller holds controls. RELEASE's response is the protocol fence that returns all outstanding
// PCM descriptors, whereas STOP alone need not return them.
base::Async<SystemCallError> release(BoundDevice &device) {
  device.accepting = false;
  for (auto &slot : device.slots)
    if (slot.busy && !slot.done)
      slot.canceled = true;
  SystemCallError status = SystemCallError::kSuccess;
  if (!device.dead && device.running)
    status = co_await command(device, kStop);
  device.running = false;
  auto returned = !device.prepared;
  for (unsigned turn = 0;
       !returned && !device.dead && status == SystemCallError::kSuccess && turn < kReleases;
       ++turn) {
    status = co_await command(device, kRelease);
    returned = status == SystemCallError::kSuccess && collectOutput(device);
  }
  if (!returned || status != SystemCallError::kSuccess) {
    if (!device.dead)
      base::logError("%s did not stop playing.", device.name.c_str());
    shutdown(device);
  }
  retirePayload(device);
  // Reset or RELEASE makes DMA safe. Wake all canceled callers even on a failed device.
  for (auto &slot : device.slots)
    if (slot.busy && slot.canceled)
      wake(device, slot);
  device.prepared = false;
  device.owner = nullptr;
  co_return device.dead ? SystemCallError::kCanceled : status;
}
// Takes the device from reset to running with its four queues empty and the event buffers
// offered: at bind, and again on waking from suspend, which reset it.
bool configure(BoundDevice &device) {
  device.transport->begin();
  if (device.onPci) {
    const char *reason = nullptr;
    if (!device.pci.useMessageInterrupt(device.bars, device.messageAddress, device.messageData,
                                        reason))
      return false;
  }
  uint64_t settled;
  if (!device.transport->negotiate(0, settled))
    return false;
  for (unsigned index = 0; index < 4; ++index) {
    auto size = queueSize(index);
    if (device.transport->queueSizeMax(index) < size)
      return false;
    auto offset = index * kPageSize;
    auto &queue = device.queues[index];
    if (!queue.create(size, device.pool + offset, device.address + offset, kPageSize))
      return false;
    device.transport->startQueue(index, size, queue.layout().descriptors, queue.layout().driverRing,
                                 queue.layout().deviceRing);
  }
  for (unsigned index = 0; index < 8; ++index) {
    uint16_t head;
    if (!device.queues[kEventQueue].offer(device.address + 5 * kPageSize + index * sizeof(Event),
                                          sizeof(Event), true, head))
      return false;
    // Queue's initial free list numbers these buffers in order.
    if (head != index)
      return false;
  }
  device.transport->finish();
  device.transport->notify(kEventQueue);
  return true;
}

// A stream's parameters, for periods of `periodBytes` at the rate numbered `rate`.
base::Async<SystemCallError> setParameters(BoundDevice &device, uint32_t stream,
                                           uint32_t periodBytes, uint8_t rate) {
  Params params{kSetParams,  stream, static_cast<uint32_t>(periodBytes * kSlots),
                periodBytes, 0,      2,
                kSigned16,   rate,   0};
  co_return co_await command(device, &params, sizeof(params));
}

// Has the input stream record, with every buffer given to the device before it starts. The caller
// holds controls, here and below.
base::Async<SystemCallError> startInput(BoundDevice &device) {
  auto &capture = device.capture;
  auto status = co_await setParameters(device, capture.stream, capture.periodBytes,
                                       static_cast<uint8_t>(rateIndex(capture.rate)));
  if (status == SystemCallError::kSuccess)
    status = co_await commandStream(device, kPrepare, capture.stream);
  if (status != SystemCallError::kSuccess)
    co_return status;
  for (unsigned index = 0; index < kSlots; ++index) {
    if (!offerInput(device, index)) {
      shutdown(device);
      co_return SystemCallError::kUnexpected;
    }
  }
  device.transport->notify(kInputQueue);
  capture.arrivedAt = now();
  capture.recording = true;
  status = co_await commandStream(device, kStart, capture.stream);
  if (status != SystemCallError::kSuccess)
    capture.recording = false;
  co_return status;
}

// Stops the input stream. RELEASE returns the buffers the device holds, as it does for playback.
base::Async<bool> stopInput(BoundDevice &device) {
  auto &capture = device.capture;
  capture.recording = false;
  if (device.dead)
    co_return true;
  auto status = co_await commandStream(device, kStop, capture.stream);
  if (status == SystemCallError::kSuccess)
    status = co_await commandStream(device, kRelease, capture.stream);
  if (device.dead)
    co_return true;
  uint16_t head;
  uint32_t length;
  while (device.queues[kInputQueue].take(head, length))
    (void)takeInput(device, head, length);
  auto held = std::any_of(capture.heads.begin(), capture.heads.end(),
                          [](const auto &each) { return each.has_value(); });
  if (status != SystemCallError::kSuccess || held) {
    base::logError("%s did not stop recording.", device.name.c_str());
    shutdown(device);
  }
  co_return true;
}

base::Async<SystemCallError> BoundDevice::startRecording(const std::string &, uint32_t rate,
                                                         uint32_t frames) {
  auto held = co_await controls.lock();
  if (dead)
    co_return SystemCallError::kCanceled;
  capture.rate = rate;
  capture.periodBytes = frames * audio_input::kFrameBytes;
  auto status = co_await startInput(*this);
  if (status != SystemCallError::kSuccess) {
    base::logWarning("%s would not record (%ld).", name.c_str(), static_cast<long>(status));
    if (!dead)
      co_await stopInput(*this);
    status = SystemCallError::kNotReady;
  }
  co_return status;
}

base::Async<bool> BoundDevice::stopRecording() {
  auto held = co_await controls.lock();
  if (capture.recording)
    co_await stopInput(*this);
  co_return true;
}

// Ends a recording the device stopped giving anything for.
base::Task abandonInput(BoundDevice &device) {
  auto held = co_await device.controls.lock();
  if (!device.capture.recording || device.dead || now() - device.capture.arrivedAt < kInputPatience)
    co_return;
  base::logWarning("%s stopped recording.", device.name.c_str());
  co_await stopInput(device);
  device.input.ended(SystemCallError::kTimedOut);
}

// Stops playback and recording where they are, holding every control until resume, and resets the
// device. A recording goes on after waking as if no time had passed. The
// periods the device holds are dropped, a gap of at most the queue's length, and their
// submissions complete as played, so the producer carries on after waking rather than seeing
// playback fail.
base::Async<bool> suspend(BoundDevice &device) {
  device.suspendHeld.emplace(co_await device.controls.lock());
  device.suspended = true;
  device.resumeRunning = device.running;
  device.resumeRecording = device.capture.recording;
  if (device.dead) {
    co_return true;
  }

  if (device.running) {
    (void)co_await command(device, kStop);
    device.running = false;
  }
  // Released too, so the device gives back the buffers it holds before its reset: QEMU gives them
  // back after it, on the new queues. No longer recording, so that none is given to it again.
  if (device.capture.recording) {
    device.capture.recording = false;
    if (co_await commandStream(device, kStop, device.capture.stream) == SystemCallError::kSuccess)
      (void)co_await commandStream(device, kRelease, device.capture.stream);
  }
  if (device.dead) {
    co_return true;
  }
  device.transport->reset();
  device.capture.heads = {};

  for (auto &slot : device.slots) {
    if (slot.busy && !slot.done) {
      auto *status = reinterpret_cast<volatile TransferStatus *>(
          device.pool + kPoolOffset + (&slot - device.slots.data()) * kSlotExtent + 8);
      status->status = kOk;
      status->latencyBytes = 0;
      slot.length = sizeof(TransferStatus);
      slot.done = true;
      wake(device, slot);
    }
  }
  co_return true;
}

base::Async<bool> resume(BoundDevice &device) {
  auto started = device.dead;
  if (!device.dead && configure(device)) {
    auto status = SystemCallError::kSuccess;
    if (device.prepared) {
      status = co_await setParameters(device, device.stream, kPayloadStride, device.rate);
      if (status == SystemCallError::kSuccess) {
        status = co_await command(device, kPrepare);
      }
    }
    if ((status == SystemCallError::kSuccess) && device.resumeRunning) {
      status = co_await command(device, kStart);
      device.running = status == SystemCallError::kSuccess;
    }
    if ((status == SystemCallError::kSuccess) && device.resumeRecording) {
      status = co_await startInput(device);
    }
    started = status == SystemCallError::kSuccess;
  }

  if (!started) {
    base::logError("%s did not start again after waking.", device.name.c_str());
    shutdown(device);
  }

  device.suspended = false;
  device.suspendHeld.reset();
  device.resumed.notify();
  co_return started;
}

uint8_t *mapRegisters(BoundDevice &device, ::Device::Reader description) {
  auto extent =
      static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
  auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

  device.registerMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded);
  auto base = device.registerMapping.map(
      device.registers, rounded, desktop::MemoryPermissions::kReadWrite,
      desktop::MemoryCache::kStrongUncacheable, 0, device.registerMapping.start());

  return reinterpret_cast<uint8_t *>(base) + description.getRegisterOffset();
}

} // namespace

class AudioService : public rpc::AudioOutput::Service {
public:
  explicit AudioService(BoundDevice &device) : device_(device) {}
  base::rpc::Handled info(InfoContext context) override {
    if (device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto count = __builtin_popcountll(device_.rates);
    auto rates = context.results().initSampleRates(count);
    unsigned index = 0;
    for (unsigned rate = 0; rate < std::size(kRates); ++rate)
      if (device_.rates & (uint64_t{1} << rate))
        rates.set(index++, kRates[rate]);
    context.results().setPeriodFrames(1);
    context.results().setBufferFrames(kMaxFrames);
    context.results().setBuffers(kSlots);
    context.reply();
    co_return;
  }
  base::rpc::Handled configure(ConfigureContext context) override {
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    for (auto &slot : device_.slots)
      if (slot.busy) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
    auto output = context.params().getOutput();
    if (output.size() && output != kOutput) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto rate = rateIndex(context.params().getSampleRate());
    if (rate == std::size(kRates) || !(device_.rates & (uint64_t{1} << rate))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    base::Pageset payload, shared;
    uint64_t address = 0;
    try {
      payload = device_.access.allocateContiguous(kPayloadSize, 0, address, kPagesetRevocable);
      shared =
          payload.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                            PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite);
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
      co_return;
    }
    device_.owner = this;
    device_.payload = std::move(payload);
    device_.payloadAddress = address;
    device_.rate = static_cast<uint8_t>(rate);
    auto status = co_await setParameters(device_, device_.stream, kPayloadStride, device_.rate);
    if (status == SystemCallError::kSuccess)
      status = co_await command(device_, kPrepare);
    if (status != SystemCallError::kSuccess) {
      retirePayload(device_);
      device_.owner = nullptr;
      context.fail(status);
      co_return;
    }
    device_.prepared = device_.accepting = true;
    context.handles.pages = std::move(shared);
    context.results().setReserveFrames(static_cast<uint32_t>(kRates[rate] / kTakesASecond));
    if (context.reply() != SystemCallError::kSuccess)
      co_await release(device_);
    co_return;
  }
  base::rpc::Handled acquire(AcquireContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    size_t index = 0;
    while (index < kSlots && (device_.slots[index].busy || device_.slots[index].leased))
      ++index;
    if (index == kSlots) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (device_.nextLease == UINT64_MAX) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    auto &slot = device_.slots[index];
    slot.leased = true;
    slot.lease = ++device_.nextLease;
    context.results().setBuffer(index);
    context.results().setLease(slot.lease);
    context.results().setOffset(index * kPayloadStride);
    context.results().setCapacityFrames(kMaxFrames);
    if (context.reply() != SystemCallError::kSuccess) {
      slot.leased = false;
      slot.lease = 0;
    }
    co_return;
  }
  base::rpc::Handled discard(DiscardContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto index = context.params().getBuffer();
    if (index >= kSlots || !device_.slots[index].leased ||
        device_.slots[index].lease != context.params().getLease()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    device_.slots[index].leased = false;
    device_.slots[index].lease = 0;
    context.reply();
    co_return;
  }
  base::rpc::Handled submit(SubmitContext context) override {
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto index = context.params().getBuffer();
    if (index >= kSlots) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto &slot = device_.slots[index];
    if (!slot.leased || slot.lease != context.params().getLease()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    // Once identified, submission consumes the lease even if validation or queuing fails. An
    // error never invites the producer to reuse a token that may have reached the device.
    slot.leased = false;
    slot.lease = 0;
    auto frames = context.params().getFrames();
    if (!frames || frames > kMaxFrames) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    // Queued after waking, since a buffer given to the device now would be lost with its reset.
    while (device_.suspended && !device_.dead) {
      co_await device_.resumed;
    }

    slot.done = slot.canceled = false;
    slot.length = 0;
    auto offset = kPoolOffset + index * kSlotExtent;
    memcpy(device_.pool + offset, &device_.stream, 4);
    auto *status = reinterpret_cast<volatile TransferStatus *>(device_.pool + offset + 8);
    status->status = 0xffffffff;
    status->latencyBytes = 0;
    virtio::Queue::Buffer buffers[] = {
        {device_.address + offset, 4, false},
        {device_.payloadAddress + index * kPayloadStride, frames * 4, false},
        {device_.address + offset + 8, sizeof(TransferStatus), true}};
    if (!device_.queues[kOutputQueue].offer(buffers, 3, slot.head)) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    slot.busy = true;
    slot.deadline = now() + 5000000;
    device_.transport->notify(kOutputQueue);
    co_await Completed(device_, slot);
    auto error =
        slot.canceled || device_.dead ? SystemCallError::kCanceled : result(status->status);
    auto latency = status->latencyBytes / 4;
    if (!slot.canceled && !device_.dead && slot.length != sizeof(TransferStatus))
      error = SystemCallError::kUnexpected;
    slot.busy = false;
    if (error != SystemCallError::kSuccess)
      context.fail(error);
    else {
      context.results().setLatencyFrames(latency);
      context.reply();
    }
    co_return;
  }
  base::rpc::Handled start(StartContext context) override {
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this || !device_.accepting || device_.running) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto status = co_await command(device_, kStart);
    if (status == SystemCallError::kSuccess) {
      device_.running = true;
      for (auto &slot : device_.slots)
        if (slot.busy)
          slot.deadline = now() + 5000000;
      context.reply();
    } else
      context.fail(status);
    co_return;
  }
  base::rpc::Handled stop(StopContext context) override {
    auto held = co_await device_.controls.lock();
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (device_.owner != this) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto status = co_await release(device_);
    if (status == SystemCallError::kSuccess)
      context.reply();
    else
      context.fail(status);
    co_return;
  }
  base::rpc::Handled outputs(OutputsContext context) override {
    if (context.params().getSince() == kOutputsGeneration) {
      if (waitingOutputs_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waitingOutputs_ = true;
      while (!ended && !device_.dead) {
        co_await device_.ended;
      }
      waitingOutputs_ = false;
    }
    if (ended || device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto output = context.results().initOutputs(1)[0];
    output.setIdentifier(kOutput);
    output.setName("Speakers");
    output.setIdentity(("virtio-sound:" + device_.name).c_str());
    output.setKind(::AudioOutput::OutputKind::BUILT_IN);
    context.results().setGeneration(kOutputsGeneration);
    context.reply();
  }
  static void disconnected(void *state) {
    auto &service = *static_cast<AudioService *>(state);
    service.ended = true;
    service.device_.ended.notify();
    service.device_.executor.spawn(service.cleanup());
  }
  bool ended = false, cleaned = false;

private:
  base::Task cleanup() {
    auto held = co_await device_.controls.lock();
    if (device_.owner == this)
      co_await release(device_);
    cleaned = true;
  }
  BoundDevice &device_;
  bool waitingOutputs_ = false;
};
class DeviceServer : public rpc::DeviceProvider::Service {
public:
  DeviceServer(base::Executor &executor, BoundDevice &device)
      : executor_(executor), device_(device) {}
  base::rpc::Handled connect(ConnectContext context) override {
    base::Channel client = context.paramHandles.client.take();
    if (device_.dead) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (context.params().getClass() == kInputClass) {
      device_.input.connect(std::move(client));
      context.reply();
      co_return;
    }
    // Callers that have gone, with no call still being answered, and whose stop of the device has
    // run.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle() && caller->service.cleaned;
    });
    auto caller = std::make_unique<Caller>(device_);
    caller->server =
        std::make_unique<rpc::AudioOutput::Server>(executor_, std::move(client), caller->service);
    caller->server->onEnded(AudioService::disconnected, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }
  base::rpc::Handled suspend(SuspendContext context) override {
    (void)co_await virtio_sound::suspend(device_);
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (!co_await virtio_sound::resume(device_)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    shutdown(device_);
    context.reply();
    co_return;
  }

private:
  struct Caller {
    explicit Caller(BoundDevice &device) : service(device) {}
    AudioService service;
    std::unique_ptr<rpc::AudioOutput::Server> server;
  };
  base::Executor &executor_;
  BoundDevice &device_;
  std::vector<std::unique_ptr<Caller>> callers_;
};
class VirtioSound : public rpc::DriverProvider::Service {
public:
  explicit VirtioSound(base::Executor &executor) : executor_(executor) {}
  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport = context.paramHandles.transport.take();

    // Claimed first, so every exit path closes them; a decline leaves nothing behind. The handles
    // arrived in this process's table with the message, and the interrupt line stays held until
    // closed.
    auto device = std::make_unique<BoundDevice>(executor_);
    device->name = name;
    device->registers = desktop::base::Pageset(context.paramHandles.registers.release());
    device->interrupt = context.paramHandles.interrupt.take();
    device->dma = desktop::base::Pageset(context.paramHandles.dma.release());
    device->access = context.paramHandles.access.take();
    desktop::base::Channel told = context.paramHandles.manager.take();

    if (!device->registers.valid() || !device->dma.valid()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Which bus the device is on, which decides how it is reached. An MMIO transport's registers
    // are in the window bind named; a PCI function's window is its configuration space, and
    // everything else must be read from there.
    auto onPci = false;
    for (auto identifier : description.getIdentifiers()) {
      std::string_view text = identifier.cStr();
      if (text.starts_with("pci:")) {
        onPci = true;
        break;
      }
    }

    const char *reason = nullptr;

    try {
      auto registers = mapRegisters(*device, description);

      if (!onPci) {
        if (!device->mmio.attach(registers, reason)) {
          // An empty transport is normal, not a fault. The virt board publishes 32 regardless of
          // what is attached, and which device occupies one can only be learned by mapping it and
          // reading the device ID register.
          if (reason) {
            desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
          }

          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }

        device->transport = &device->mmio;
      } else if (!device->pci.probe(registers, reason)) {
        if (reason) {
          desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
        }

        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // A PCI function's registers are wherever its capabilities say, not where bind pointed. Each is
    // requested by the number its capability gives, which is why the bus driver publishes a window
    // per base address register, including empty ones.
    if (onPci) {
      desktop::base::rpc::Client transport(executor_, std::move(told),
                                           desktop::rpc::DeviceManager::kInterfaceId);
      desktop::rpc::DeviceManager::Client manager(transport);
      transport.start();

      auto needed = device->pci.neededRegisters();
      for (unsigned bar = 0; bar < 6; ++bar) {
        if (!(needed & (1u << bar))) {
          continue;
        }

        auto request = manager.regionRequest();
        request.setIndex(1 + bar);

        auto response = co_await request.send();
        if (!response.ok()) {
          desktop::base::logWarning("Declining %s: register %u is missing.", name.c_str(), bar);
          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }

        try {
          auto offset = static_cast<size_t>(response.results().getOffset());
          auto extent = offset + static_cast<size_t>(response.results().getSize());
          auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);

          device->regions.emplace_back(response.handles.pages.release());
          device->regionMappings.push_back(
              desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded));

          auto mapped = device->regionMappings.back().map(
              device->regions.back(), rounded, desktop::MemoryPermissions::kReadWrite,
              desktop::MemoryCache::kStrongUncacheable, 0, device->regionMappings.back().start());

          device->bars[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
        } catch (const std::exception &thrown) {
          desktop::base::logError("Could not map %s's register %u: %s.", name.c_str(), bar,
                                  thrown.what());
          context.fail(desktop::SystemCallError::kNotFound);
          co_return;
        }
      }

      if (!device->pci.attach(device->bars, reason)) {
        desktop::base::logDebug("Declining %s: %s.", name.c_str(), reason);
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      device->transport = &device->pci;
      device->onPci = true;

      // For a PCI function, the interrupt is a message it sends rather than a wire it asserts.
      try {
        device->interrupt = desktop::base::InterruptRef::createMessage(
            device->access, device->messageAddress, device->messageData);
      } catch (const std::exception &thrown) {
        desktop::base::logDebug("Declining %s: it has no interrupt (%s).", name.c_str(),
                                thrown.what());
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      transport.stop();
    }

    if (!device->interrupt.valid()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    if (device->transport->deviceId() != desktop::virtio::Transport::kDeviceSound) {
      desktop::base::logDebug("Declining %s: it is virtio device %u.", name.c_str(),
                              device->transport->deviceId());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    try {
      if (!start(*device, description)) {
        device->transport->fail();
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not start %s: %s.", name.c_str(), thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    // Retain DMA and coroutine state even if discovery fails; shutdown cancels the pumps.
    auto *bound = device.get();
    devices_.push_back(std::move(device));
    executor_.spawn(pump(*bound));
    executor_.spawn(watchdog(*bound));
    if (!co_await discover(*bound)) {
      shutdown(*bound);
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    auto devicePointer = bound;
    auto pair = desktop::base::Channel::create();

    servers_.push_back(std::make_unique<DeviceServer>(executor_, *devicePointer));
    devicePointer->providerServer = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *servers_.back());
    devicePointer->providerServer->start();

    desktop::base::logInfo("Took %s: virtio device %u from vendor %x, interrupt %u.", name.c_str(),
                           devicePointer->transport->deviceId(),
                           devicePointer->transport->vendorId(), description.getInterruptNumber());

    context.handles.provider = std::move(pair.second);
    // configure() began with a reset, so nothing a driver before this one left the device doing
    // still runs.
    context.results().setReset(true);
    if (devicePointer->capture.present)
      context.results().initPresents(1).set(0, kInputClass);

    context.reply();
    co_return;
  }

private:
  bool start(BoundDevice &device, ::Device::Reader description) {
    auto extent = static_cast<size_t>(description.getDmaSize());
    if (extent < kDmaSize)
      return false;
    device.dmaMapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
    device.pool = reinterpret_cast<uint8_t *>(
        device.dmaMapping.map(device.dma, extent, MemoryPermissions::kReadWrite,
                              MemoryCache::kWriteBack, 0, device.dmaMapping.start()));
    device.address = description.getDmaAddress();
    device.timer = base::Timer::create();
    return configure(device);
  }
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, VirtioSound &driver)
      : executor_(executor), driver_(driver) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  VirtioSound &driver_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};

} // namespace desktop::virtio_sound

int main(int, char *argv[], char *[]) {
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

  desktop::virtio_sound::VirtioSound driver(executor);
  desktop::virtio_sound::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
