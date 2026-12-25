/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest
 *   Desktop VM Manager
 **********************************************************/
#include "machine.h"
#include "../agent.h"
#include "devices.h"
#include "disk.h"
#include "gpu.h"
#include "hotplug.h"
#include "sound.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/object.h>
#include <base/system/system.h>
#include <chrono>
#include <time.h>
#include <unistd.h>

namespace desktop::vms::worker {

void Machine::stop(int status) { _exit(status); }

bool Machine::start(SavedGuest *saved) {
  // Linux adds memory in sections of 128 MB, and the region it plugs more into is whole sections.
  constexpr uint64_t kSection = uint64_t{128} << 20;
  auto pluggable = (configuration_.most > configuration_.bytes)
                       ? (configuration_.most - configuration_.bytes) & ~(kSection - 1)
                       : 0;
  auto error = memory_.create(configuration_.memory, configuration_.bytes, pluggable);
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not make Linux's memory (%d).", static_cast<int>(error));
    return false;
  }

  // The system image above the memory, at a gigabyte, where Linux can map it whole.
  constexpr uint64_t kGigabyte = uint64_t{1} << 30;
  imageAddress_ = (std::max(memory_.top(), kHighStart) + kGigabyte - 1) & ~(kGigabyte - 1);
  error = memory_.mapImage(configuration_.image, imageAddress_, configuration_.imageSize);
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not map Linux's system image (%d).", static_cast<int>(error));
    return false;
  }

  // The window Linux maps files into, past the system image: as large as its memory, up to a
  // gigabyte, since Linux spends 64 bytes of memory on each page of the window. A whole number of
  // sections.
  auto windowSize = (std::min(configuration_.bytes, kGigabyte) + kSection - 1) & ~(kSection - 1);
  auto windowAddress =
      (imageAddress_ + configuration_.imageSize + kGigabyte - 1) & ~(kGigabyte - 1);
  window_ = std::make_unique<Window>(configuration_.memory, windowAddress, windowSize);
  if (!window_->start()) {
    base::logWarning("Linux reads files through copies: its window could not be made.");
    window_.reset();
  }

  // The region Linux plugs more memory into, at the next gigabyte past the window.
  auto pluggableAddress = (windowAddress + windowSize + kGigabyte - 1) & ~(kGigabyte - 1);
  if (pluggable &&
      ((error = memory_.mapPluggable(pluggableAddress)) != SystemCallError::kSuccess)) {
    base::logWarning("Linux cannot grow past %llu MB: its memory could not be mapped (%d).",
                     static_cast<unsigned long long>(configuration_.bytes >> 20),
                     static_cast<int>(error));
    pluggable = 0;
  }

  // The aperture Linux maps the GPU's buffers into, at the next gigabyte past that.
  if (configuration_.gpu) {
    gpuIdentity_ = configuration_.gpu->identity();
    auto apertureAddress = (pluggableAddress + pluggable + kGigabyte - 1) & ~(kGigabyte - 1);
    aperture_ = std::make_unique<Aperture>(configuration_.memory, apertureAddress);
    if (!aperture_->start()) {
      base::logWarning("Linux has no GPU: its buffers could not be mapped.");
      aperture_.reset();
    }
  }

  early_ = base::logEnabled(base::LogLevel::kDebug);
  makeInterruptController();
  devices_.push_back(std::make_unique<virtio::Console>(memory_, line(0)));
  auto sockets = std::make_unique<virtio::Sockets>(memory_, line(1), lock_);
  sockets_ = sockets.get();
  devices_.push_back(std::move(sockets));
  devices_.push_back(std::make_unique<virtio::PersistentMemory>(memory_, line(2), imageAddress_,
                                                                configuration_.imageSize));
  devices_.push_back(std::make_unique<virtio::Entropy>(memory_, line(3)));
  auto balloon = std::make_unique<virtio::Balloon>(memory_, line(4));
  balloon_ = balloon.get();
  devices_.push_back(std::move(balloon));
  if (configuration_.disk >= 0) {
    auto disk = std::make_unique<virtio::Disk>(memory_, line(5), lock_, configuration_.disk,
                                               configuration_.diskSize,
                                               base::Channel(configuration_.holes));
    configuration_.disk = -1;
    configuration_.holes = ChannelHandle();
    disk->start();
    disk_ = disk.get();
    devices_.push_back(std::move(disk));
  }
  auto files =
      std::make_unique<virtio::Files>(memory_, line(static_cast<unsigned>(devices_.size())), lock_,
                                      std::move(configuration_.folders), window_.get());
  files_ = files.get();
  files->tellWith([this](const std::string &message) {
    std::lock_guard held(lock_);
    return sockets_->tell(message);
  });
  files->start();
  devices_.push_back(std::move(files));
  if (pluggable) {
    auto hotplug = std::make_unique<virtio::HotplugMemory>(
        memory_, line(static_cast<unsigned>(devices_.size())), pluggableAddress, pluggable);
    hotplug_ = hotplug.get();
    hotplug_->exhausted = [this] { exhausted(); };
    devices_.push_back(std::move(hotplug));
  }
  if (aperture_) {
    auto gpu = std::make_unique<virtio::Gpu>(memory_, line(static_cast<unsigned>(devices_.size())),
                                             lock_, std::move(configuration_.gpu), *aperture_);
    gpu_ = gpu.get();
    devices_.push_back(std::move(gpu));
  }
  auto sound =
      std::make_unique<virtio::Sound>(memory_, line(static_cast<unsigned>(devices_.size())), lock_);
  sound_ = sound.get();
  devices_.push_back(std::move(sound));
  sockets_->user = configuration_.user;
  sockets_->network = configuration_.network;
  sockets_->zone = std::move(configuration_.zone);
  sockets_->bridged = bridged;
  sockets_->commanded = commanded;
  sockets_->wanted = [this] {
    if (paused()) {
      resume();
      base::logDebug("Linux resumed for a connection to it.");
    }
  };
  sockets_->listener = [this](agent::Type type, std::string_view payload) {
    agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    if (type == agent::Type::kHello) {
      (void)reader.u32();
      auto replayer = reader.u32();
      files_->replayer(reader.failed() ? 0 : replayer);
    }
    if (((type == agent::Type::kHello) || (type == agent::Type::kApplication) ||
         (type == agent::Type::kApplications) || (type == agent::Type::kHome) ||
         (type == agent::Type::kOpenLink)) &&
        told) {
      told(type, payload);
    }
    if (type == agent::Type::kReplayed) {
      auto batch = reader.u32();
      if (!reader.failed()) {
        files_->replayed(batch);
      }
    }
    if (type == agent::Type::kPressure) {
      grow(kNormalLeft);
    }
    if (type == agent::Type::kContainers) {
      auto running = reader.u32();
      if (!reader.failed()) {
        sockets_->containers(running != 0);
      }
    }
    if ((type == agent::Type::kSaving) && saving) {
      saving();
    }
    if ((type == agent::Type::kProcessList) && listed) {
      listed(payload);
    }
    if ((type == agent::Type::kReclaimed) && reclaimed) {
      auto freed = reader.u64();
      if (!reader.failed()) {
        reclaimed(freed);
      }
    }
  };
  if ((error = sockets_->start()) != SystemCallError::kSuccess) {
    base::logError("Could not start Linux's sockets (%d).", static_cast<int>(error));
    return false;
  }

  if (saved) {
    return restore(*saved);
  }
  sockets_->saveFirst = true;
  if (!load() || !build()) {
    return false;
  }
  startFirst();
  return true;
}

uint64_t Machine::read(uint64_t address, unsigned size) {
  if ((address >= kDevicesStart) && (address - kDevicesStart < devices_.size() * kDeviceSize)) {
    auto &device = *devices_[(address - kDevicesStart) / kDeviceSize];
    return device.read(address & (kDeviceSize - 1), size);
  }
  return readOther(address, size);
}

void Machine::write(uint64_t address, unsigned size, uint64_t value) {
  if ((address >= kDevicesStart) && (address - kDevicesStart < devices_.size() * kDeviceSize)) {
    auto &device = *devices_[(address - kDevicesStart) / kDeviceSize];
    device.write(address & (kDeviceSize - 1), size, static_cast<uint32_t>(value));
    return;
  }
  writeOther(address, size, value);
}

bool Machine::windowFault(uint64_t address, SystemCallError error) {
  if (aperture_ && aperture_->contains(address)) {
    if (!aperture_->fault(address, error)) {
      waitForRoom("Linux is waiting for memory to map the GPU's buffers.");
    }
    return true;
  }
  if (!window_ || !window_->contains(address)) {
    return false;
  }
  switch (window_->fault(address, error)) {
  case Window::Fault::kAgain:
    return true;
  case Window::Fault::kFull:
    waitForRoom("Linux is waiting for room on the volume of a file it writes.");
    return true;
  case Window::Fault::kNotMapped:
    break;
  }
  return false;
}

void Machine::waitForRoom(const char *why) {
  timespec now = {};
  clock_gettime(CLOCK_MONOTONIC, &now);
  auto seconds = static_cast<uint64_t>(now.tv_sec);
  auto logged = roomLogged_.load();
  if (((seconds - logged >= 60) || !logged) &&
      roomLogged_.compare_exchange_strong(logged, seconds)) {
    base::logWarning("%s", why);
  }
  std::unique_lock guard(pauseLock_);
  pauseChanged_.wait_for(guard, std::chrono::seconds(1), [&] { return pausing_.load(); });
}

void Machine::serial(uint8_t byte) {
  if (byte == '\n') {
    base::logDebug("Linux: %s", serialLine_.c_str());
    serialLine_.clear();
  } else if (byte != '\r') {
    serialLine_ += static_cast<char>(byte);
  }
}

void Machine::stopped() {
  if (running_.fetch_sub(1) == 1) {
    base::logInfo("Linux stopped.");
    stop(0);
  }
  std::lock_guard guard(pauseLock_);
  pauseChanged_.notify_all();
}

void Machine::pause() {
  std::unique_lock guard(pauseLock_);
  if (pausing_.load()) {
    return;
  }
  // A processor that has not yet seen pausing_ is kicked out of the guest, or out of its next
  // entry if it is not in it.
  pausing_.store(true);
  for (auto &processor : processors_) {
    if (auto vcpu = processor.load()) {
      (void)base::vcpuKick(static_cast<VcpuHandle>(vcpu));
    }
  }
  pauseChanged_.wait(guard, [&] { return parked_ >= running_.load(); });
  VcpuSystemState system;
  if (readCount(system)) {
    pausedCount_ = guestCount(system);
  }
}

void Machine::resume() {
  {
    std::lock_guard guard(pauseLock_);
    if (!pausing_.load()) {
      return;
    }
    // Its time goes on from when it paused.
    VcpuSystemState system;
    if (readCount(system)) {
      countOffset_ = system.countOffset + pausedCount_ - guestCount(system);
    }
    pausing_.store(false);
    pauseChanged_.notify_all();
  }
  timespec time = {};
  clock_gettime(CLOCK_REALTIME, &time);
  auto nanoseconds = static_cast<int64_t>(time.tv_sec) * 1000000000 + time.tv_nsec;
  std::lock_guard guard(lock_);
  sockets_->tell(agent::Writer(agent::Type::kTime).i64(nanoseconds).finish());
}

bool Machine::readCount(VcpuSystemState &system) const {
  for (uint32_t number = 0; number < kGuestMostVcpus; ++number) {
    auto vcpu = static_cast<VcpuHandle>(processors_[number].load());
    if (live_[number].load() &&
        (base::vcpuReadState(vcpu, VcpuStateKind::kSystem, &system, sizeof(system)) ==
         SystemCallError::kSuccess)) {
      return true;
    }
  }
  return false;
}

void Machine::setCount(VcpuHandle vcpu) {
  VcpuSystemState system;
  auto error = base::vcpuReadState(vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  if (error == SystemCallError::kSuccess) {
    system.countOffset = countOffset_;
    error = base::vcpuWriteState(vcpu, VcpuStateKind::kSystem, &system, sizeof(system));
  }
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not set the time of Linux's processor (%d).", static_cast<int>(error));
    stop(1);
  }
}

SystemCallError Machine::keepCount(VcpuHandle vcpu, VcpuSystemState &state) {
  VcpuSystemState made;
  auto error = base::vcpuReadState(vcpu, VcpuStateKind::kSystem, &made, sizeof(made));
  if (error == SystemCallError::kSuccess) {
    state.countOffset = made.countOffset + guestCount(state) - guestCount(made);
  }
  return error;
}

void Machine::give(VcpuHandle vcpu, VcpuExit &exit) {
  if (!exit.changes) {
    return;
  }
  (void)base::vcpuKick(vcpu);
  auto error = base::vcpuRun(vcpu, &exit);
  if (error != SystemCallError::kSuccess) {
    base::logError("Linux's processor stopped (%d).", static_cast<int>(error));
    stop(1);
  }
}

void Machine::park(VcpuHandle vcpu) {
  {
    std::unique_lock guard(pauseLock_);
    parked_ += 1;
    pauseChanged_.notify_all();
    pauseChanged_.wait(guard, [&] { return !pausing_.load(); });
    parked_ -= 1;
  }
  setCount(vcpu);
}

bool Machine::askSave(bool terminals) {
  std::lock_guard guard(lock_);
  return sockets_->tell(
      agent::Writer(agent::Type::kSave).u32(terminals ? agent::kSaveTerminals : 0).finish());
}

bool Machine::saveable() {
  std::lock_guard guard(lock_);
  return sockets_->saveable() && !(gpu_ && gpu_->inUse());
}

bool Machine::drew() {
  std::lock_guard guard(lock_);
  return gpu_ && gpu_->worked();
}

void Machine::shareBuffer(uint32_t number, std::function<void(base::Channel)> found) {
  std::lock_guard guard(lock_);
  if (!gpu_) {
    found(base::Channel());
    return;
  }
  gpu_->share(number, std::move(found));
}

bool Machine::playing() {
  std::lock_guard guard(lock_);
  return sound_->playing();
}

std::vector<uint32_t> Machine::ports() {
  std::lock_guard guard(lock_);
  return sockets_->ports();
}

void Machine::answer() {
  std::lock_guard guard(lock_);
  sockets_->answer();
}

bool Machine::reclaim(uint64_t most) {
  std::lock_guard guard(lock_);
  return sockets_->tell(agent::Writer(agent::Type::kReclaim).u64(most).finish());
}

bool Machine::listProcesses() {
  std::lock_guard guard(lock_);
  return sockets_->tell(agent::Writer(agent::Type::kProcesses).finish());
}

void Machine::linkOpened(uint32_t request, bool opened) {
  std::lock_guard guard(lock_);
  (void)sockets_->tell(
      agent::Writer(agent::Type::kLinkOpened).u32(request).u32(opened ? 1 : 0).finish());
}

void Machine::windows(bool open) {
  std::lock_guard guard(lock_);
  sockets_->windows(open);
}

virtio::Balloon::Statistics Machine::statistics() {
  std::lock_guard guard(lock_);
  return balloon_->statistics();
}

void Machine::setZone(std::string message) {
  std::lock_guard guard(lock_);
  sockets_->zone = std::move(message);
  (void)sockets_->tell(sockets_->zone);
}

void Machine::refresh() {
  std::lock_guard guard(lock_);
  balloon_->refresh();
}

void Machine::balloon(uint32_t pages) {
  std::lock_guard guard(lock_);
  balloon_->target(pages);
}

uint32_t Machine::ballooned() {
  std::lock_guard guard(lock_);
  return balloon_->held();
}

uint64_t Machine::bytes() {
  std::lock_guard guard(lock_);
  return memory_.bytes() + (hotplug_ ? hotplug_->plugged() : 0);
}

uint64_t Machine::most() {
  std::lock_guard guard(lock_);
  return memory_.bytes() + (hotplug_ ? hotplug_->size() : 0);
}

int64_t Machine::margin(uint64_t left) {
  SystemMemoryInfo host = {};
  ObjectInfo held = {};
  if ((base::systemMemoryInfo(&host) != SystemCallError::kSuccess) ||
      (base::objectInfo(memory_.pages(), &held) != SystemCallError::kSuccess)) {
    return 0;
  }
  auto available = host.freePages + host.cachedPages + host.lazyPages;
  // What Linux may touch without asking again, each page of which the host then has to find.
  auto let =
      (memory_.bytes() + std::max(hotplug_->requested(), hotplug_->plugged())) / host.pageSize;
  auto untouched = let - std::min(let, held.pageset.residentPages);
  return (static_cast<int64_t>(available) -
          static_cast<int64_t>(host.totalPages / left + untouched)) *
         static_cast<int64_t>(host.pageSize);
}

uint64_t Machine::excess() {
  std::lock_guard guard(lock_);
  return hotplug_ ? static_cast<uint64_t>(std::max<int64_t>(-margin(kLeastLeft), 0)) : 0;
}

void Machine::grow(uint64_t left) {
  // A quarter more than Linux has, and at least kLeastGrowth, as far as the host can spare it. Less
  // than kWorthwhile would only keep Linux from killing the process that fills its memory.
  constexpr uint64_t kLeastGrowth = uint64_t{256} << 20;
  constexpr uint64_t kWorthwhile = uint64_t{32} << 20;
  if (!hotplug_) {
    return;
  }
  // Unplugging as the guest pauses stalls Linux's processes too.
  if (hotplug_->requested() < hotplug_->plugged()) {
    return;
  }
  auto asked = hotplug_->requested();
  auto spare = static_cast<uint64_t>(std::max<int64_t>(margin(left), 0));
  auto growth = std::min(std::max(kLeastGrowth, (memory_.bytes() + asked) / 4), spare);
  if (growth < kWorthwhile) {
    base::logDebug("Linux is short of memory, and the computer has none to spare.");
    return;
  }
  hotplug_->request(asked + growth);
  if (hotplug_->requested() > asked) {
    base::logDebug(
        "Linux is short of memory and may grow to %llu MB.",
        static_cast<unsigned long long>((memory_.bytes() + hotplug_->requested()) >> 20));
  }
}

void Machine::exhausted() {
  // It waits for what it is still plugging in.
  if (hotplug_->requested() > hotplug_->plugged()) {
    return;
  }
  // What it was unplugging is wanted after all.
  if (hotplug_->requested() < hotplug_->plugged()) {
    hotplug_->request(hotplug_->plugged());
  }
  // Linux kills a process if it is let have no more. Where the host has none to spare, that is
  // better than the host ending the worker, and all of Linux with it.
  grow(kLeastLeft);
}

bool Machine::shrink(uint64_t most) {
  // What Linux keeps free of what it plugged in, for what it does next.
  constexpr uint64_t kKeep = uint64_t{128} << 20;
  std::lock_guard guard(lock_);
  if (!hotplug_ || !hotplug_->plugged()) {
    return false;
  }
  auto statistics = balloon_->statistics();
  if (!statistics.known || (statistics.free <= kKeep)) {
    return false;
  }
  auto plugged = hotplug_->plugged();
  hotplug_->request(plugged - std::min({plugged, statistics.free - kKeep, most}));
  return hotplug_->requested() < plugged;
}

bool Machine::shrinking() {
  std::lock_guard guard(lock_);
  return hotplug_ && (hotplug_->requested() < hotplug_->plugged());
}

void Machine::settle() {
  std::lock_guard guard(lock_);
  // Linux may have run out of memory meanwhile, and be plugging in more.
  if (hotplug_ && (hotplug_->requested() < hotplug_->plugged())) {
    hotplug_->request(hotplug_->plugged());
  }
}
} // namespace desktop::vms::worker
