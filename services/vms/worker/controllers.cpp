/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Game controllers in Linux
 *   Desktop VM Manager
 **********************************************************/
#include "controllers.h"
#include "../../../drivers/hid/report.h"
#include "../agent.h"
#include "holding.h"
#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/system/channel.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <hid.rpc.h>
#include <string>
#include <time.h>
#include <utility>

namespace desktop::vms::worker {
namespace {

// How many input reports one read takes.
constexpr uint32_t kMostReports = 32;

// The most of what Linux is sent that waits for room in the channel. Input past that is dropped:
// each report says all of where the controller is, so the next makes up for it.
constexpr size_t kMostWaiting = size_t{16} << 10;

// The most one read of the channel takes.
constexpr size_t kMostRead = size_t{16} << 10;

// How long the display is kept on after a person last did something.
constexpr auto kPlaying = std::chrono::seconds(30);

// What of a stick's or a trigger's range it moves by as a person plays, rather than as it rests.
constexpr int64_t kMovement = 8;

// The generic desktop page's axes, X to the dial, and its hat switch.
constexpr uint32_t kUsageFirstAxis = 0x30;
constexpr uint32_t kUsageLastAxis = 0x37;
constexpr uint32_t kUsageHat = 0x39;

// Linux's numbers for the buses a controller may be on, and the errors it is answered with.
constexpr uint32_t kBusUsb = 0x03;
constexpr uint32_t kBusBluetooth = 0x05;
constexpr uint32_t kBusI2c = 0x18;
constexpr uint32_t kBusSpi = 0x1c;
constexpr uint32_t kErrorIo = 5;
constexpr uint32_t kErrorAccess = 13;

uint32_t busOf(::HidBus bus) {
  switch (bus) {
  case ::HidBus::BLUETOOTH:
    return kBusBluetooth;
  case ::HidBus::I2C:
    return kBusI2c;
  case ::HidBus::SPI:
    return kBusSpi;
  default:
    return kBusUsb;
  }
}

uint32_t errorOf(SystemCallError status) {
  if (status == SystemCallError::kSuccess) {
    return 0;
  }
  return (status == SystemCallError::kAccessDenied) ? kErrorAccess : kErrorIo;
}

uint64_t microseconds() {
  timespec time = {};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000 + static_cast<uint64_t>(time.tv_nsec) / 1000;
}

std::vector<uint8_t> bytesOf(std::string_view text) { return {text.begin(), text.end()}; }

// Tells what a person does on a controller from what it sends however it is held: readings of its
// motion, its battery and the time change with every report.
class Play {
public:
  explicit Play(const hid::ReportMap &reports) : identified_(reports.identified()) {
    for (const auto &field : reports.fields()) {
      auto button = field.usagePage == hid::kPageButton;
      auto axis = (field.usagePage == hid::kPageGenericDesktop) &&
                  (field.usage >= kUsageFirstAxis) && (field.usage <= kUsageLastAxis);
      auto hat = (field.usagePage == hid::kPageGenericDesktop) && (field.usage == kUsageHat);
      if (field.variable && (field.count == 1) && (button || axis || hat)) {
        watched_.push_back({field, axis, false, 0});
      }
    }
  }

  // Whether `report`, which starts with its ID where they have one, says something was pressed or
  // moved since the last.
  bool in(std::string_view report) {
    const auto *body = reinterpret_cast<const uint8_t *>(report.data());
    auto size = report.size();
    uint8_t id = 0;
    if (identified_) {
      if (!size) {
        return false;
      }
      id = body[0];
      ++body;
      --size;
    }
    auto played = false;
    for (auto &watched : watched_) {
      if (watched.field.reportId != id) {
        continue;
      }
      auto value = hid::fieldValue(watched.field, body, size);
      auto range = int64_t{watched.field.logicalMaximum} - watched.field.logicalMinimum;
      auto moved = std::abs(int64_t{value} - watched.last);
      if (watched.known && (watched.axis ? (moved * kMovement < range) : !moved)) {
        continue;
      }
      played = played || watched.known;
      watched.known = true;
      watched.last = value;
    }
    return played;
  }

private:
  struct Watched {
    hid::Field field;
    bool axis;
    bool known;
    int32_t last;
  };
  bool identified_;
  std::vector<Watched> watched_;
};
} // namespace

// One controller, from being given until it is unplugged or the agent ends the connection. The
// coroutines that serve it each hold it, so it lasts as long as any of them.
class Controllers::Link : public std::enable_shared_from_this<Link> {
public:
  Link(Controllers &owner, base::Channel device)
      : owner_(owner), changed_(owner.executor_),
        transport_(owner.executor_, std::move(device), rpc::HidDevice::kInterfaceId),
        device_(transport_) {}

  void start() { owner_.executor_.spawn(run(shared_from_this())); }

  void pausedChanged() { wanted(); }

private:
  using Self = std::shared_ptr<Link>;

  static base::Task run(Self link) {
    link->transport_.start();
    auto answer = co_await link->device_.describeRequest().send();
    if (!answer.ok()) {
      base::logWarning("A game controller could not be read (%d).",
                       static_cast<int>(answer.status()));
      link->end();
      co_return;
    }
    auto about = answer.results();
    std::string name = about.getName().size() ? about.getName().cStr() : "Game controller";
    std::vector<uint16_t> collections;
    for (auto collection : about.getCollections()) {
      collections.push_back(collection);
    }
    auto whole = about.getReportDescriptor();
    auto descriptor = hid::descriptorOf(whole.begin(), whole.size(), collections);
    hid::ReportMap reports;
    if (about.getWithheld() || !reports.parse(descriptor.data(), descriptor.size())) {
      base::logInfo("%s is not given to Linux: it is more than a game controller.", name.c_str());
      link->end();
      co_return;
    }
    link->play_ = std::make_unique<Play>(reports);

    ChannelHandle ends[2];
    if (base::channelCreate(&ends[0], &ends[1]) != SystemCallError::kSuccess) {
      link->end();
      co_return;
    }
    link->channel_ = base::Channel(ends[0]);
    link->owner_.connect_(ends[1]);
    link->send(agent::Writer(agent::Type::kController)
                   .u32(busOf(about.getBus()))
                   .u32(about.getVendor())
                   .u32(about.getProduct())
                   .u32(about.getVersion())
                   .text(name)
                   .text(about.getSerial().cStr())
                   .bytes(descriptor.data(), descriptor.size())
                   .finish());
    base::logInfo("Linux has the game controller %s.", name.c_str());
    link->name_ = std::move(name);
    link->owner_.executor_.spawn(listen(link));
    link->owner_.executor_.spawn(follow(link));
    co_await link->forward();
    link->end();
  }

  // Unplugs the controller from Linux once it has gone, which reading it would not find while
  // nothing wants what it reports.
  static base::Task follow(Self link) {
    (void)co_await base::Awaitable(link->owner_.executor_, link->transport_.channel(),
                                   kSignalPeerClosed);
    link->end();
  }

  // Sends Linux what the controller reports while it is wanted, until the controller has gone.
  base::Async<bool> forward() {
    while (!ended_) {
      if (!wanting_) {
        co_await changed_;
        continue;
      }
      auto request = device_.readRequest();
      request.setCount(kMostReports);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return true;
      }
      for (auto report : answer.results().getReports()) {
        // What was reported while nothing wanted it is out of date.
        if (ended_ || !wanting_ || (report.getTime() && (report.getTime() < since_))) {
          continue;
        }
        auto data = report.getData();
        std::string_view bytes(reinterpret_cast<const char *>(data.begin()), data.size());
        if (play_->in(bytes)) {
          owner_.played();
        }
        if (waiting_ <= kMostWaiting) {
          send(agent::Writer(agent::Type::kControllerInput)
                   .bytes(bytes.data(), bytes.size())
                   .finish());
        }
      }
    }
    co_return true;
  }

  // Does what Linux asks of the controller, one thing after another, until the agent ends the
  // connection.
  static base::Task listen(Self link) {
    auto bytes = std::make_unique<uint8_t[]>(kMostRead);
    agent::Framer framer;
    while (!link->ended_) {
      agent::Type type;
      std::string payload;
      auto malformed = false;
      if (framer.next(type, payload, malformed)) {
        if (co_await link->handle(type, payload)) {
          continue;
        }
        malformed = true;
      }
      if (malformed) {
        base::logError("Linux asked something of a game controller that makes no sense.");
        break;
      }
      ChannelReceiveArguments arguments = {};
      arguments.bytes = bytes.get();
      arguments.size = kMostRead;
      arguments.mode = ChannelReadMode::kPartial;
      auto error = base::channelReceive(link->channel_.handle(), &arguments);
      if (error == SystemCallError::kNotReady) {
        co_await base::Awaitable(link->owner_.executor_, link->channel_.handle());
        continue;
      }
      if ((error != SystemCallError::kSuccess) || !arguments.size) {
        break;
      }
      framer.add(bytes.get(), arguments.size);
    }
    link->end();
  }

  base::Async<bool> handle(agent::Type type, const std::string &payload) {
    agent::Reader reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
    switch (type) {
    case agent::Type::kControllerUse:
      used_ = reader.u32() != 0;
      wanted();
      break;

    case agent::Type::kGetReport: {
      auto request = reader.u32();
      auto report = reader.u32();
      if (reader.failed()) {
        break;
      }
      auto ask = device_.getFeatureRequest();
      ask.setReportId(static_cast<uint8_t>(report));
      auto answer = co_await ask.send();
      auto reply = agent::Writer(agent::Type::kReport);
      reply.u32(request).u32(errorOf(answer.status()));
      if (answer.ok()) {
        auto body = answer.results().getReport();
        reply.bytes(body.begin(), body.size());
      }
      send(reply.finish());
      break;
    }

    case agent::Type::kSetReport: {
      auto request = reader.u32();
      auto kind = reader.u32();
      auto report = static_cast<uint8_t>(reader.u32());
      auto body = bytesOf(reader.rest());
      if (reader.failed()) {
        break;
      }
      auto status = SystemCallError::kSuccess;
      if (kind == agent::kFeatureReport) {
        auto ask = device_.setFeatureRequest();
        ask.setReportId(report);
        ask.setReport(kj::arrayPtr(body.data(), body.size()));
        status = (co_await ask.send()).status();
      } else {
        auto ask = device_.setOutputRequest();
        ask.setReportId(report);
        ask.setReport(kj::arrayPtr(body.data(), body.size()));
        status = (co_await ask.send()).status();
      }
      if (request) {
        send(agent::Writer(agent::Type::kReport).u32(request).u32(errorOf(status)).finish());
      }
      break;
    }

    default:
      co_return false;
    }
    co_return !reader.failed();
  }

  // Takes note of whether what the controller reports is wanted, from now on if so.
  void wanted() {
    auto wanting = used_ && !owner_.paused_;
    if (std::exchange(wanting_, wanting) != wanting) {
      since_ = microseconds();
      changed_.notify();
    }
  }

  // Sends what is to be sent, in order, as the channel has room.
  void send(std::string message) {
    if (ended_) {
      return;
    }
    waiting_ += message.size();
    outgoing_.push_back(std::move(message));
    flush();
  }

  void flush() {
    while (!ended_ && !outgoing_.empty()) {
      const auto &message = outgoing_.front();
      auto error =
          base::channelWrite(channel_.handle(), message.data(), message.size(), nullptr, 0);
      if (error == SystemCallError::kNotReady) {
        if (!std::exchange(writing_, true)) {
          owner_.executor_.spawn(write(shared_from_this()));
        }
        return;
      }
      // Any other failure is the far end's going, which listen finds.
      if (error != SystemCallError::kSuccess) {
        outgoing_.clear();
        waiting_ = 0;
        return;
      }
      waiting_ -= message.size();
      outgoing_.pop_front();
    }
  }

  static base::Task write(Self link) {
    co_await base::Awaitable(link->owner_.executor_, link->channel_.handle(),
                             kSignalWritable | kSignalPeerClosed);
    link->writing_ = false;
    link->flush();
  }

  // Unplugs the controller from Linux, and lets go of it.
  void end() {
    if (std::exchange(ended_, true)) {
      return;
    }
    if (!name_.empty()) {
      base::logInfo("Linux no longer has the game controller %s.", name_.c_str());
    }
    channel_.reset();
    transport_.close();
    changed_.notify();
  }

  Controllers &owner_;
  base::Waiters changed_;
  base::rpc::Client transport_;
  rpc::HidDevice::Client device_;
  std::unique_ptr<Play> play_;
  base::Channel channel_;
  // Once Linux has it, what it is called.
  std::string name_;
  bool ended_ = false;

  // Whether a program in Linux has a controller open, and whether what this one reports is wanted,
  // since when, in microseconds on the monotonic clock.
  bool used_ = false;
  bool wanting_ = false;
  uint64_t since_ = 0;

  std::deque<std::string> outgoing_;
  size_t waiting_ = 0;
  bool writing_ = false;
};

Controllers::Controllers(base::Executor &executor,
                         std::function<void(ChannelHandle channel)> connect)
    : executor_(executor), connect_(std::move(connect)) {}

Controllers::~Controllers() = default;

void Controllers::add(base::Channel device) {
  if (!started_) {
    waiting_.push_back(std::move(device));
    return;
  }
  std::erase_if(links_, [](const std::weak_ptr<Link> &link) { return link.expired(); });
  auto link = std::make_shared<Link>(*this, std::move(device));
  links_.push_back(link);
  link->start();
}

void Controllers::start() {
  started_ = true;
  for (auto &device : std::exchange(waiting_, {})) {
    add(std::move(device));
  }
}

void Controllers::setPaused(bool paused) {
  paused_ = paused;
  for (auto &each : links_) {
    if (auto link = each.lock()) {
      link->pausedChanged();
    }
  }
}

void Controllers::played() {
  playedAt_ = microseconds();
  if (!std::exchange(holding_, true)) {
    executor_.spawn(hold());
  }
}

base::Task Controllers::hold() {
  auto held = co_await holdDisplay(executor_, "playing with a controller");
  auto timer = base::Timer::create();
  constexpr auto kMost = static_cast<uint64_t>(std::chrono::microseconds(kPlaying).count());
  for (;;) {
    auto since = microseconds() - playedAt_;
    if (since >= kMost) {
      break;
    }
    timer.setAfter(std::chrono::microseconds(kMost - since));
    co_await base::Awaitable(executor_, timer.handle());
  }
  holding_ = false;
}
} // namespace desktop::vms::worker
