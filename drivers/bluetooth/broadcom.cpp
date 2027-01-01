/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over Broadcom's PCIe transport
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Linux's hci_bcm4377.c, under its MIT license.
 * Copyright (C) The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "broadcom.h"

#include <algorithm>
#include <array>
#include <base/log.h>
#include <base/timer.h>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::bluetooth {
namespace {
using namespace std::chrono_literals;
using broadcom::Rings;
using broadcom::Transfer;

constexpr size_t kPageSize = 0x1000;

// The chip, and what differs between it and its relatives.
constexpr uint16_t kChip = 0x4387;
constexpr uint32_t kOtp = 0x413c;

// Which of the chip's own addresses its windows show, in its configuration space.
struct Setting {
  size_t offset;
  uint32_t value;
};
constexpr Setting kWindowSettings[] = {
    {0x80, 0x18002000}, {0x70, 0x18109000}, {0x74, 0x18011000},
    {0x78, 0x18106000}, {0x84, 0x19000000},
};
constexpr size_t kSubsystem = 0x88;
constexpr uint32_t kSubsystemSet = 1u << 16;
constexpr uint32_t kSubsystemClear = 1u << 19;

// The first window's registers.
constexpr unsigned kRegisters = 0;
constexpr size_t kRegistersSize = 0x5000;
constexpr uint32_t kFirmwareDoorbell = 0x140;
constexpr uint32_t kLinkControl = 0x144;
constexpr uint32_t kSleepControl = 0x150;
constexpr uint32_t kUnquiesce = 0;
constexpr uint32_t kAwake = 2;
constexpr uint32_t kQuiesce = 3;
constexpr uint32_t kDoorbell = 0x174;
constexpr uint32_t kDoorbellRing = 1u << 5;
constexpr unsigned kDoorbellNumber = 8;
constexpr unsigned kDoorbellValue = 16;
constexpr uint32_t kHostWindow = 0x590;

// The third window's: how far the controller got, and where things are in the host's memory.
constexpr unsigned kMemory = 2;
constexpr size_t kMemorySize = 0x201000;
constexpr uint32_t kContextHigh = 0x200450;
constexpr uint32_t kStage = 0x200454;
constexpr uint32_t kLink = 0x20045c;
constexpr uint32_t kFirmwareLow = 0x200478;
constexpr uint32_t kFirmwareHigh = 0x20047c;
constexpr uint32_t kFirmwareSize = 0x200480;
constexpr uint32_t kContextLow = 0x20048c;
constexpr uint32_t kLinkWindow = 0x200494;

constexpr uint32_t kStageFirmware = 2;
constexpr uint32_t kLinkReady = 1;
constexpr uint32_t kLinkRunning = 2;
constexpr uint32_t kGone = 0xffffffff;

// The controller reaches one window of the host's addresses, of this size at most.
constexpr uint32_t kReach = 0xfffffe00;
constexpr uint64_t kDmaLimit = uint64_t{kReach} & ~uint64_t{kPageSize - 1};

// The chip fails if its windows are touched too soon after a reset: within about 50 ms, as Linux
// found, which gives it twice that.
constexpr auto kSettle = 100ms;

// How long the firmware may take to start, and the rest, as Linux allows, except for a command,
// which it gives ten seconds.
constexpr auto kBootWait = 5000ms;
constexpr auto kWait = 1000ms;
constexpr auto kCommandWait = 2000ms;

// What is read of the devicetree's node for it.
constexpr const char *kBoard = "brcm,board-type";
constexpr const char *kAddress = "local-bd-address";
constexpr const char *kCalibration = "brcm,taurus-cal-blob";
constexpr const char *kBeamCalibration = "brcm,taurus-bf-cal-blob";

// The step of the chip whose calibration is the one for beamforming.
constexpr const char *kBeamStepping = "c2";

constexpr uint8_t kEventCommandComplete = 0x0e;
constexpr uint8_t kEventHardwareError = 0x10;
} // namespace

BroadcomController::BroadcomController(base::Executor &executor, std::string name)
    : executor_(executor), name_(std::move(name)), changed_(executor) {}

// The tasks hold `alive_`, so one finishing after this sees it gone and stops.
BroadcomController::~BroadcomController() {
  *alive_ = false;
  changed_.notify();
}

uint32_t BroadcomController::read(unsigned window, uint32_t offset) const {
  return *reinterpret_cast<volatile uint32_t *>(function_.window(window) + offset);
}

void BroadcomController::write(unsigned window, uint32_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(function_.window(window) + offset) = value;
}

bool BroadcomController::share(Shared &memory, size_t size) {
  auto rounded = (size + kPageSize - 1) & ~(kPageSize - 1);
  try {
    memory.pages = function_.access().allocateContiguous(rounded, kDmaLimit, memory.address);
    memory.mapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    memory.bytes = reinterpret_cast<uint8_t *>(
        memory.mapping.map(memory.pages, rounded, MemoryPermissions::kReadWrite,
                           MemoryCache::kWriteBack, 0, memory.mapping.start()));
  } catch (const std::exception &thrown) {
    base::logError("Could not allocate memory for %s: %s.", name_.c_str(), thrown.what());
    return false;
  }
  return true;
}

base::Async<bool> BroadcomController::open(base::Pageset configuration, size_t offset, size_t size,
                                           base::Device access, rpc::DeviceManager::Client &manager,
                                           base::Channel function) {
  if (!function.valid() ||
      !co_await function_.claim(name_, std::move(configuration), offset, size, std::move(access),
                                manager, (1u << kRegisters) | (1u << kMemory), /*table=*/false)) {
    co_return false;
  }
  if ((function_.windowSize(kRegisters) < kRegistersSize) ||
      (function_.windowSize(kMemory) < kMemorySize)) {
    base::logWarning("Declining %s: its windows are smaller than expected.", name_.c_str());
    co_return false;
  }

  busTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(function),
                                                      rpc::PciFunction::kInterfaceId);
  bus_ = std::make_unique<rpc::PciFunction::Client>(*busTransport_);
  busTransport_->start();
  auto described = co_await drivers::readNode(executor_, *bus_,
                                              {kBoard, kAddress, kCalibration, kBeamCalibration});
  if (!described || drivers::textOf(*described, kBoard).empty()) {
    base::logWarning("Declining %s: the devicetree does not describe it.", name_.c_str());
    co_return false;
  }
  properties_ = std::move(*described);
  board_ = drivers::textOf(properties_, kBoard);

  // Stopped, so that nothing a driver before this one gave the controller is used again.
  if (!co_await resetFunction() || !co_await files_.open(executor_, name_) ||
      !share(memory_, Rings::kSize)) {
    co_return false;
  }
  fresh_ = true;
  rings_.emplace(
      memory_.bytes, memory_.address,
      [this](uint16_t doorbell, uint16_t head) {
        write(kRegisters, kDoorbell,
              (uint32_t{head} << kDoorbellValue) | (uint32_t{doorbell} << kDoorbellNumber) |
                  kDoorbellRing);
      },
      &base::deviceFence);
  executor_.spawn(pump());
  base::logInfo("%s is a Broadcom Bluetooth controller on board %s.", name_.c_str(),
                board_.c_str());
  co_return true;
}

base::Async<bool> BroadcomController::pause(std::chrono::milliseconds length) {
  auto timer = base::Timer::create();
  timer.setAfter(length);
  co_return (co_await base::Awaitable(executor_, timer.handle())) == SystemCallError::kSuccess;
}

base::Async<bool> BroadcomController::waitFor(std::function<bool()> done,
                                              std::chrono::milliseconds limit) {
  auto expired = std::make_shared<bool>(false);
  if (!done()) {
    executor_.spawn([](base::Executor &executor, base::Waiters &waiters,
                       std::shared_ptr<bool> expired, std::shared_ptr<bool> alive,
                       std::chrono::milliseconds limit) -> base::Task {
      auto timer = base::Timer::create();
      timer.setAfter(limit);
      (void)co_await base::Awaitable(executor, timer.handle());
      *expired = true;
      if (*alive) {
        waiters.notify();
      }
    }(executor_, changed_, expired, alive_, limit));
  }
  while (!done() && !*expired) {
    co_await changed_;
  }
  co_return done();
}

// The bus resets the function, which closes its windows onto the chip and turns its message
// interrupt off.
base::Async<bool> BroadcomController::resetFunction() {
  reachable_ = false;
  auto reset = co_await bus_->resetRequest().send();
  if (!reset.ok()) {
    base::logError("%s could not be reset: %ld.", name_.c_str(), static_cast<long>(reset.status()));
    co_return false;
  }
  auto configuration = [this](size_t offset) {
    return reinterpret_cast<volatile uint32_t *>(function_.configuration() + offset);
  };
  for (const auto &setting : kWindowSettings) {
    *configuration(setting.offset) = setting.value;
  }
  *configuration(kSubsystem) = (*configuration(kSubsystem) & ~kSubsystemClear) | kSubsystemSet;
  if (!function_.programInterrupt(name_)) {
    co_return false;
  }
  co_await pause(kSettle);
  stage_ = read(kMemory, kStage);
  link_ = read(kMemory, kLink);
  reachable_ = stage_ != kGone;
  if (stage_ || link_) {
    base::logError("%s is at stage %u, %u after its reset.", name_.c_str(), stage_, link_);
    co_return false;
  }
  co_return true;
}

// Which firmware it takes, and that read.
bool BroadcomController::identify() {
  if (!firmware_.empty()) {
    return true;
  }
  std::array<uint8_t, broadcom::kOtpSize> otp;
  for (size_t i = 0; i < otp.size(); ++i) {
    otp[i] = function_.window(kRegisters)[kOtp + i];
  }
  chip_ = broadcom::readOtp(otp);
  if (!chip_) {
    base::logError("%s does not say which chip it is.", name_.c_str());
    return false;
  }

  auto find = [this](const char *suffix) -> std::vector<uint8_t> {
    auto names = broadcom::fileNames(kChip, *chip_, board_, suffix);
    for (const auto &name : names) {
      if (auto file = files_.read(name)) {
        base::logInfo("%s takes %s, %zu bytes.", name_.c_str(), name.c_str(), file->size());
        return std::move(*file);
      }
    }
    base::logError("%s needs %s, which the firmware of this Mac does not have.", name_.c_str(),
                   names[0].c_str());
    return {};
  };
  settings_ = find("ptb");
  firmware_ = settings_.empty() ? std::vector<uint8_t>() : find("bin");
  return !firmware_.empty();
}

// The ROM fetches the firmware, checks it, and runs it.
base::Async<bool> BroadcomController::boot() {
  Shared image;
  if (!share(image, firmware_.size())) {
    co_return false;
  }
  std::memcpy(image.bytes, firmware_.data(), firmware_.size());
  base::deviceFence();

  write(kRegisters, kHostWindow, 0);
  write(kRegisters, kHostWindow + 4, 0);
  write(kRegisters, kHostWindow + 8, kReach);
  write(kMemory, kFirmwareLow, static_cast<uint32_t>(image.address));
  write(kMemory, kFirmwareHigh, static_cast<uint32_t>(image.address >> 32));
  write(kMemory, kFirmwareSize, static_cast<uint32_t>(firmware_.size()));
  write(kRegisters, kFirmwareDoorbell, 0);

  auto booted = co_await waitFor([this] { return stage_ == kStageFirmware; }, kBootWait);
  if (!booted) {
    // It may still be reading the firmware, whose memory goes once it is reset.
    base::logError("%s did not start its firmware; it is at stage %u.", name_.c_str(),
                   read(kMemory, kStage));
    fresh_ = co_await resetFunction();
  }
  try {
    function_.access().unmap(image.pages);
  } catch (const std::exception &thrown) {
    base::logError("Could not take back the memory of %s's firmware: %s.", name_.c_str(),
                   thrown.what());
  }
  co_return booted;
}

// The firmware is told where the rings are, in two steps.
base::Async<bool> BroadcomController::connect() {
  write(kRegisters, kLinkControl, kLinkReady);
  if (!co_await waitFor([this] { return link_ == kLinkReady; }, kWait)) {
    base::logError("%s's firmware is not ready for its rings: %u.", name_.c_str(),
                   read(kMemory, kLink));
    co_return false;
  }
  rings_->reset();
  auto context = rings_->context();
  write(kMemory, kLinkWindow, 0);
  write(kMemory, kLinkWindow + 4, 0);
  write(kMemory, kLinkWindow + 8, kReach);
  write(kMemory, kContextLow, static_cast<uint32_t>(context));
  write(kMemory, kContextHigh, static_cast<uint32_t>(context >> 32));
  write(kRegisters, kLinkControl, kLinkRunning);
  if (!co_await waitFor([this] { return link_ == kLinkRunning; }, kWait)) {
    base::logError("%s's firmware did not take its rings: %u.", name_.c_str(),
                   read(kMemory, kLink));
    co_return false;
  }
  co_return true;
}

base::Async<bool> BroadcomController::makeRings() {
  for (unsigned step = 0; step < Rings::kSteps; ++step) {
    controlTaken_.clear();
    write(kRegisters, kSleepControl, kAwake);
    auto sent = rings_->make(step);
    if (!sent || !co_await waitFor(
                     [&] {
                       return std::find(controlTaken_.begin(), controlTaken_.end(), *sent) !=
                              controlTaken_.end();
                     },
                     kWait)) {
      base::logError("%s did not make ring %u.", name_.c_str(), step);
      co_return false;
    }
    rings_->made(step);
  }
  co_return true;
}

base::Async<std::optional<std::vector<uint8_t>>>
BroadcomController::request(std::vector<uint8_t> command) {
  // Of the event: its code, length, how many commands may follow, the opcode, and the status.
  constexpr size_t kOpcode = 3, kStatus = 5;
  answer_.reset();
  if (!enqueue(Transfer::kCommands, command)) {
    co_return std::nullopt;
  }
  auto answered = [&] {
    return answer_ && (answer_->size() > kStatus) && ((*answer_)[kOpcode] == command[0]) &&
           ((*answer_)[kOpcode + 1] == command[1]);
  };
  if (!co_await waitFor([&] { return answered() || faulted_; }, kCommandWait) || !answered()) {
    base::logError("%s did not answer command %02x%02x.", name_.c_str(), command[1], command[0]);
    co_return std::nullopt;
  }
  if (auto status = (*answer_)[kStatus]) {
    base::logError("%s refused command %02x%02x: %02x.", name_.c_str(), command[1], command[0],
                   status);
    co_return std::nullopt;
  }
  co_return std::vector<uint8_t>(answer_->begin() + kStatus + 1, answer_->end());
}

base::Async<bool> BroadcomController::sendAll(const std::vector<std::vector<uint8_t>> &commands,
                                              const char *what) {
  for (const auto &command : commands) {
    if (!co_await request(command)) {
      base::logError("%s did not take its %s.", name_.c_str(), what);
      co_return false;
    }
  }
  co_return true;
}

base::Async<bool> BroadcomController::configure() {
  auto which = (chip_->stepping == kBeamStepping) ? kBeamCalibration : kCalibration;
  auto calibration = properties_.find(which);
  if (calibration == properties_.end()) {
    base::logError("The devicetree has no calibration for %s.", name_.c_str());
    co_return false;
  }
  co_return co_await sendAll(broadcom::calibrationCommands(calibration->second), "calibration") &&
      co_await sendAll(broadcom::boardCommands(settings_), "board's settings") &&
      co_await setAddress();
}

// The chip does not know its address, which the devicetree has from the Mac.
base::Async<bool> BroadcomController::setAddress() {
  auto own = co_await request(broadcom::command(broadcom::kReadAddress));
  if (!own) {
    co_return false;
  }
  if (!broadcom::isDefaultAddress(kChip, *own)) {
    co_return true;
  }
  auto given = properties_.find(kAddress);
  if ((given == properties_.end()) || (given->second.size() != broadcom::kAddressSize)) {
    base::logError("The devicetree has no address for %s.", name_.c_str());
    co_return false;
  }
  co_return (co_await request(broadcom::command(broadcom::kWriteAddress, given->second)))
      .has_value();
}

base::Async<bool> BroadcomController::start() {
  started_ = false;
  faulted_ = false;
  asleep_ = false;
  commands_.clear();
  data_.clear();
  voice_.clear();
  auto before = std::chrono::steady_clock::now();
  if ((!std::exchange(fresh_, false) && !co_await resetFunction()) || !identify() ||
      !co_await boot() || !co_await connect() || !co_await makeRings() || !co_await configure()) {
    co_return false;
  }
  started_ = true;
  auto took = std::chrono::steady_clock::now() - before;
  base::logInfo(
      "%s runs the firmware of step %s with antennas %s, started in %lld ms.", name_.c_str(),
      chip_->stepping.c_str(), chip_->vendor.c_str(),
      static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()));
  co_return true;
}

bool BroadcomController::running() const { return started_ && !faulted_ && !asleep_; }

base::Async<bool> BroadcomController::sleep(bool idle) {
  asleep_ = true;
  dozing_ = started_ && !faulted_ && idle;
  if (!started_ || faulted_) {
    co_return false;
  }
  write(kRegisters, kSleepControl, kQuiesce);
  co_return true;
}

// Its firmware is gone if it lost its power meanwhile, or its bus reset it.
base::Async<bool> BroadcomController::wake() {
  if (!std::exchange(dozing_, false) || (read(kMemory, kStage) != kStageFirmware) ||
      !function_.programInterrupt(name_)) {
    co_return false;
  }
  write(kRegisters, kSleepControl, kUnquiesce);
  asleep_ = false;
  look();
  flush();
  co_return true;
}

void BroadcomController::fault(const char *why) {
  if (faulted_) {
    return;
  }
  faulted_ = true;
  base::logError("%s: %s; it is at stage %u, %u.", name_.c_str(), why, stage_, link_);
  changed_.notify();
  if (error_) {
    error_(pw::Status::Unavailable());
  }
  if (onFault_) {
    onFault_(why);
  }
}

// The interrupt, acknowledged first, so that one for what comes after counts as new.
base::Task BroadcomController::pump() {
  auto alive = alive_;
  for (;;) {
    auto status = co_await base::Awaitable(executor_, function_.interrupt().handle());
    if (!*alive) {
      co_return;
    }
    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for %s's interrupt failed (%d).", name_.c_str(),
                     static_cast<int>(status));
      co_return;
    }
    (void)function_.interrupt().acknowledge();
    look();
  }
}

// How far the controller is, and what is in the rings: taken out of them first, and only then
// handed on, since that may come back here.
void BroadcomController::look() {
  if (!reachable_) {
    return;
  }
  auto stage = read(kMemory, kStage);
  auto link = read(kMemory, kLink);
  if ((stage != stage_) || (link != link_)) {
    base::logDebug("%s is at stage %u, %u.", name_.c_str(), stage, link);
    stage_ = stage;
    link_ = link;
    changed_.notify();
    if (started_ && !asleep_ && ((stage != kStageFirmware) || (link > kLinkRunning))) {
      fault("its firmware stopped");
      return;
    }
  }
  if ((stage == kGone) || (link != kLinkRunning)) {
    return;
  }

  std::vector<Packet> received;
  auto sense = rings_->poll(
      [this](Transfer ring, uint16_t number) {
        if (ring == Transfer::kControl) {
          controlTaken_.push_back(number);
          changed_.notify();
        }
      },
      [&received](Transfer ring, std::span<const uint8_t> bytes) {
        received.push_back({ring, {bytes.begin(), bytes.end()}});
      });
  if (!sense) {
    base::logWarning("%s put something in its rings that makes no sense.", name_.c_str());
  }
  flush();
  for (auto &packet : received) {
    if (packet.ring == Transfer::kEvents) {
      broadcom::correctEvent(packet.bytes);
    }
    deliver(packet);
  }
}

// A packet from the controller, to Sapphire while a transport is lent. Before that only the answer
// to a command is looked for. An HCI Hardware Error is a fault.
void BroadcomController::deliver(const Packet &packet) {
  const auto &bytes = packet.bytes;
  auto little16 = [&bytes](size_t at) { return bytes[at] | (bytes[at + 1] << 8); };
  size_t whole = 0;
  if (packet.ring == Transfer::kEvents) {
    whole = (bytes.size() >= 2) ? 2u + bytes[1] : 0;
  } else if (packet.ring == Transfer::kDataIn) {
    whole = (bytes.size() >= 4) ? 4u + static_cast<size_t>(little16(2)) : 0;
  } else {
    whole = (bytes.size() >= 3) ? 3u + bytes[2] : 0;
  }
  if (!whole || (whole > bytes.size())) {
    base::logWarning("%s sent a packet that is cut off.", name_.c_str());
    return;
  }
  pw::span<const std::byte> packetBytes(reinterpret_cast<const std::byte *>(bytes.data()), whole);

  if (packet.ring == Transfer::kEvents) {
    if (running_ && event_) {
      event_(packetBytes);
    } else if (bytes[0] == kEventCommandComplete) {
      answer_ = bytes;
      changed_.notify();
    }
    if (bytes[0] == kEventHardwareError) {
      base::logError("%s reported hardware error %02x.", name_.c_str(), whole >= 3 ? bytes[2] : 0);
      fault("the controller reported a hardware error");
    }
  } else if (running_ && (packet.ring == Transfer::kDataIn) && acl_) {
    acl_(packetBytes);
  } else if (running_ && (packet.ring == Transfer::kVoiceIn) && sco_) {
    sco_(packetBytes);
  }
}

// Puts a packet in a ring. The register before it has the controller listen, which it stops doing
// once it has been idle.
std::optional<uint16_t> BroadcomController::enqueue(Transfer ring,
                                                    std::span<const uint8_t> packet) {
  write(kRegisters, kSleepControl, kAwake);
  return rings_->send(ring, packet);
}

void BroadcomController::flush() {
  if (!started_ || asleep_ || faulted_) {
    return;
  }
  for (auto [ring, queue] :
       {std::pair{Transfer::kCommands, &commands_}, std::pair{Transfer::kDataOut, &data_},
        std::pair{Transfer::kVoiceOut, &voice_}}) {
    while (!queue->empty() && rings_->room(ring)) {
      if (!enqueue(ring, queue->front())) {
        base::logWarning("%s cannot be sent a packet of %zu bytes.", name_.c_str(),
                         queue->front().size());
      }
      queue->pop_front();
    }
  }
}

void BroadcomController::Initialize(pw::Callback<void(pw::Status)> complete,
                                    pw::Callback<void(pw::Status)> error) {
  if (faulted_ || !started_) {
    complete(pw::Status::Unavailable());
    return;
  }
  error_ = std::move(error);
  running_ = true;
  complete(pw::OkStatus());
}

// The transport closing goes away after this, so nothing it gave is called again.
void BroadcomController::Close(pw::Callback<void(pw::Status)> callback) {
  running_ = false;
  event_ = nullptr;
  acl_ = nullptr;
  sco_ = nullptr;
  error_ = nullptr;
  commands_.clear();
  data_.clear();
  voice_.clear();
  callback(pw::OkStatus());
}

void BroadcomController::SendCommand(pw::span<const std::byte> command) {
  send(Transfer::kCommands, command);
}

void BroadcomController::SendAclData(pw::span<const std::byte> data) {
  send(Transfer::kDataOut, data);
}

void BroadcomController::SendScoData(pw::span<const std::byte> data) {
  send(Transfer::kVoiceOut, data);
}

void BroadcomController::send(Transfer ring, pw::span<const std::byte> packet) {
  if (!running_ || faulted_ || packet.empty()) {
    return;
  }
  const auto *bytes = reinterpret_cast<const uint8_t *>(packet.data());
  auto &queue = (ring == Transfer::kCommands)  ? commands_
                : (ring == Transfer::kDataOut) ? data_
                                               : voice_;
  queue.emplace_back(bytes, bytes + packet.size());
  flush();
}

// Voice needs nothing set up here: its packets have rings of their own.
void BroadcomController::ConfigureSco(ScoCodingFormat, ScoEncoding, ScoSampleRate,
                                      pw::Callback<void(pw::Status)> callback) {
  callback(pw::OkStatus());
}

void BroadcomController::ResetSco(pw::Callback<void(pw::Status)> callback) {
  callback(pw::OkStatus());
}

void BroadcomController::GetFeatures(pw::Callback<void(FeaturesBits)> callback) {
  callback(FeaturesBits::kHciSco);
}

void BroadcomController::EncodeVendorCommand(
    pw::bluetooth::VendorCommandParameters,
    pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) {
  callback(pw::Status::Unimplemented());
}
} // namespace desktop::bluetooth
