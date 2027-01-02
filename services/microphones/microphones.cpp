/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The microphone service
 *   Desktop Microphone Service
 **********************************************************/
#include "feed.h"
#include "item.h"

#include <algorithm>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/places.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <memory>
#include <microphones.capnp.h>
#include <microphones.rpc.h>
#include <optional>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <utility>
#include <vector>

// The machine's microphones, shared between the programs that may use them and named on the bar
// while one does. A driver records for one connection, this service's, and each program is given
// its own copy at the rate and in the periods it asked for: a program that is slow, or that has
// stopped, neither holds the others back nor hears any more. See services/microphones.md.
namespace desktop::microphones {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr uint32_t kDeviceFrameBytes = 4;

// How long the bar goes on naming the programs that recorded, so that one that records for a moment
// is seen.
constexpr auto kLinger = std::chrono::seconds(5);

// The rate devices are asked for where they have it, and how many periods a second they are asked
// to send.
constexpr uint32_t kPreferredRate = 48000, kPeriodsASecond = 100;

// What a program may ask for: periods of 5 to 100 milliseconds.
constexpr uint32_t kLowestRate = 8000, kHighestRate = 192000;
constexpr uint32_t kMostPeriodsASecond = 200, kFewestPeriodsASecond = 10;

// A program's places: one being read and the rest waiting, so one asking for 10 ms periods may be
// 150 ms late.
constexpr uint32_t kPlaces = 16;

constexpr size_t wholePages(size_t bytes) { return (bytes + kPageSize - 1) & ~(kPageSize - 1); }

class Connection;
class Control;

// Memory shared with a driver to read or a program to write.
struct Shared {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *memory = nullptr;

  void map(size_t size, MemoryPermissions permissions) {
    mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    memory = reinterpret_cast<uint8_t *>(mapping.map(pages, size, permissions));
  }
};

// A device that records, and its recording while a program uses it.
struct Device {
  struct Input {
    std::string identifier, name, identity;
    // How well it suits a program that names none, against others: the higher the better.
    int rank = 0;
  };
  // The driver's name for it, and its inputs, in the order it prefers them.
  std::string name;
  std::vector<Input> inputs;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::AudioInput::Client> client;

  // Whether it has said what it records and listed its inputs, or never will; whether it has gone;
  // and whether it failed to record, after which it is passed over until a program starts to record
  // or its inputs change.
  bool listed = false, gone = false, failed = false;
  uint32_t rate = 0, frames = 0;

  // The recording: which input it is from, and a count that ends the task reading the last one.
  bool recording = false;
  std::string input;
  uint64_t runs = 0;
  Shared sound;
  uint32_t placeSize = 0, places = 0;
};

// A device's input, as a program wants it.
struct Target {
  std::shared_ptr<Device> device;
  std::string input;
};

class Service : public bar::Actions {
public:
  explicit Service(base::Executor &executor);
  ~Service() override;

  // Follows the devices the machine has, from the first connection on.
  void begin() {
    if (!std::exchange(following_, true)) {
      executor_.spawn(follow());
    }
  }
  void connectItem(base::Channel client) { publisher_.connect(std::move(client)); }
  void connectProgram(base::Channel client, std::string program, base::Process payer);
  void connectControl(base::Channel client);

  // The bar's slider, Mute and inputs.
  void setLevel(double percent) override { changeLevel(percent); }
  void setToggle(std::string, bool on) override { changeMuted(on); }
  void choose(std::string identity) override { (void)chooseInput(identity); }

  void changeLevel(double level);
  void changeMuted(bool muted);
  void toggleMuted();
  bool chooseInput(const std::string &identity);

  base::Executor &executor() { return executor_; }
  double level() const { return level_; }
  bool muted() const { return muted_; }
  uint32_t gain() const { return muted_ ? 0 : gainOfLevel(level_); }
  uint32_t generation() const { return generation_; }
  uint32_t stateGeneration() const { return stateGeneration_; }
  base::Waiters &changed() { return changed_; }
  std::vector<std::string> programs() const;

  // Whether every device there is has listed its inputs.
  bool known() const;
  // The microphones, under names no two share, and the identity of the one to record from.
  std::vector<Listed> microphones() const;
  std::string chosen() const;
  // The input a program that asked for `identity` is to hear: that one while it is listed, and
  // otherwise the chosen one.
  std::optional<Target> targetOf(const std::string &identity) const;

  // Has each device record what the programs want of it, and nothing else, and tells each program
  // which it hears. One of these runs at a time.
  base::Async<bool> settle();
  // Has settle try the devices that failed again.
  void forgive() {
    for (const auto &device : devices_) {
      device->failed = false;
    }
  }

private:
  struct Listener {
    Connection *connection = nullptr;
    Target target;
    bool named = false;
  };
  base::Task follow();
  base::Task followInputs(std::shared_ptr<Device> device);
  base::Task settleLater();
  base::Async<bool> start(std::shared_ptr<Device> device, const std::string &input);
  base::Async<bool> stop(Device &device);
  base::Task pull(std::shared_ptr<Device> device, uint64_t run);
  void inputsChanged();
  void stateChanged();
  void usesChanged();
  void show();
  base::Task linger(uint64_t use);
  base::Task forgetToggle(uint64_t toggle);

  void openSettings();
  void keep(const char *key, settings::Value value);
  base::Task save();

  base::Task hold();
  base::Async<base::Event> takeHold(std::string reason);

  base::Executor &executor_;
  bool following_ = false, devicesKnown_ = false;
  std::unique_ptr<base::rpc::Client> registryTransport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> registry_;
  std::vector<std::shared_ptr<Device>> devices_;
  std::vector<std::unique_ptr<Connection>> connections_;
  std::vector<std::unique_ptr<Control>> controls_;

  // The generations of the list and of the level, the mute and who records; told of both, and of
  // connections closing.
  uint32_t generation_ = 1, stateGeneration_ = 1;
  base::Waiters changed_;
  base::AsyncMutex settling_;
  bool settleQueued_ = false;

  double level_ = 50;
  bool muted_ = false;
  std::string preferred_;
  std::unique_ptr<settings::Store> settings_;
  // Destroyed before its store.
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  base::Timer saveTimer_;
  bool saving_ = false;

  std::vector<std::string> programs_, last_;
  uint64_t useChanges_ = 0;
  // Whether a key muted or unmuted them within kLinger, and how many times one has.
  bool toggled_ = false;
  uint64_t toggles_ = 0;
  bar::Publisher publisher_;

  // The hold that keeps the machine awake while a program records, and what it says.
  base::Event hold_;
  std::string held_;
  bool holding_ = false;
  std::unique_ptr<base::rpc::Client> powerTransport_;
  std::unique_ptr<rpc::PowerHold::Client> power_;
};

// A program's connection.
class Connection : public rpc::Microphones::Service {
public:
  Connection(microphones::Service &service, base::Channel channel, std::string program,
             base::Process payer)
      : service_(service), program_(std::move(program)), payer_(std::move(payer)),
        changes_(service.executor()), arrived_(service.executor()),
        server_(service.executor(), std::move(channel), *this) {
    server_.onEnded([](void *self) { static_cast<Connection *>(self)->ended(); }, this);
    server_.start();
  }

  const std::string &program() const { return program_; }
  bool finished() const { return left_ && server_.finished() && server_.idle(); }

  // Whether it wants sound, which it does until it stops or there is none to be had; which
  // microphone it asked for; and the device it hears, which settle sets.
  bool wantsSound() const { return feed_ && (over_ == SystemCallError::kSuccess); }
  const std::string &identity() const { return identity_; }
  const std::shared_ptr<Device> &device() const { return device_; }
  void hear(std::shared_ptr<Device> device) {
    if (device) {
      feed_->retarget(device->rate);
    }
    device_ = std::move(device);
  }

  base::rpc::Handled list(ListContext context) override {
    auto since = context.params().getSince();
    if (since == service_.generation() || !service_.known()) {
      if (listing_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      listing_ = true;
      while (!ended_ && ((since == service_.generation()) || !service_.known())) {
        co_await service_.changed();
      }
      listing_ = false;
    }
    if (ended_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto listed = service_.microphones();
    auto results = context.results();
    auto microphones = results.initMicrophones(static_cast<unsigned>(listed.size()));
    for (unsigned index = 0; index < listed.size(); ++index) {
      microphones[index].setIdentity(listed[index].identity.c_str());
      microphones[index].setName(listed[index].name.c_str());
    }
    results.setChosen(service_.chosen().c_str());
    results.setGeneration(service_.generation());
    context.reply();
  }

  base::rpc::Handled start(StartContext context) override {
    auto params = context.params();
    std::string identity = params.getIdentity().cStr();
    auto rate = params.getSampleRate(), channels = params.getChannels(),
         frames = params.getPeriodFrames();
    auto held = co_await changes_.lock();
    if (ended_ || feed_ || (rate < kLowestRate) || (rate > kHighestRate) || !channels ||
        (channels > 2) || (frames < rate / kMostPeriodsASecond) ||
        (frames > rate / kFewestPeriodsASecond)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    while (!ended_ && !service_.known()) {
      co_await service_.changed();
    }
    auto target = service_.targetOf(identity);
    auto listed = service_.microphones();
    if (!target || (!identity.empty() &&
                    (std::ranges::find(listed, identity, &Listed::identity) == listed.end()))) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    placeSize_ = frames * channels * 2;
    auto size = wholePages(size_t{placeSize_} * kPlaces);
    try {
      sound_ = {};
      sound_.pages = base::Pageset::create(size);
      sound_.pages.alloc(0, size);
      sound_.pages.chargeIfRunning(payer_.handle());
      sound_.map(size, MemoryPermissions::kReadWrite);
      context.handles.pages = sound_.pages.duplicate(
          PagesetRights::kRead | PagesetRights::kDuplicate | PagesetRights::kTransfer);
      feed_ = std::make_unique<Feed>(rate, channels, frames, target->device->rate);
    } catch (const std::exception &thrown) {
      base::logError("No memory to record into for %s: %s.", program_.c_str(), thrown.what());
      sound_ = {};
      context.fail(base::errorOf(thrown));
      co_return;
    }
    identity_ = std::move(identity);
    frames_ = frames;
    rate_ = rate;
    position_ = 0;
    periods_ = {};
    over_ = SystemCallError::kSuccess;
    service_.forgive();
    (void)co_await service_.settle();
    if (!device_) {
      forget();
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    context.results().setPlaceSize(placeSize_);
    context.results().setPlaces(kPlaces);
    context.reply();
  }

  base::rpc::Handled next(NextContext context) override {
    if (!feed_) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (waiting_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    periods_.giveBack();
    waiting_ = true;
    auto session = sessions_;
    while ((session == sessions_) && (over_ == SystemCallError::kSuccess) && !periods_.waiting()) {
      co_await arrived_;
    }
    waiting_ = false;
    if ((session != sessions_) || !periods_.waiting()) {
      context.fail((session != sessions_) ? SystemCallError::kCanceled : over_);
      co_return;
    }
    auto period = periods_.take();
    auto results = context.results();
    results.setPlace(period.place);
    results.setFrames(frames_);
    results.setTime(period.time);
    results.setPosition(period.position);
    results.setMuted(period.muted);
    context.reply();
  }

  base::rpc::Handled stop(StopContext context) override {
    if (!(co_await leave())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
  }

  // A period of the device this hears, whose last frame was taken at `end`.
  void sound(std::span<const uint8_t> stereo, uint64_t end, bool muted) {
    feed_->add(stereo, end, service_.gain(), [&](std::span<const int16_t> samples, uint64_t time) {
      auto place = periods_.place();
      memcpy(sound_.memory + size_t{place} * placeSize_, samples.data(), placeSize_);
      std::atomic_thread_fence(std::memory_order_release);
      periods_.filled({place, time, position_, muted});
      position_ += frames_;
      arrived_.notify();
    });
  }
  // `seconds` of sound the device lost, too much of it to give as silence.
  void lost(double seconds) { position_ += static_cast<uint64_t>(std::llround(seconds * rate_)); }

  // There is nothing left to record from.
  void soundOver(SystemCallError status) {
    device_ = nullptr;
    over_ = status;
    arrived_.notify();
  }

private:
  struct Period {
    uint32_t place = 0;
    uint64_t time = 0, position = 0;
    bool muted = false;
  };

  void ended() {
    ended_ = true;
    service_.changed().notify();
    service_.executor().spawn(close());
  }
  base::Task close() {
    (void)co_await leave();
    left_ = true;
  }
  void forget() {
    feed_ = nullptr;
    device_ = nullptr;
    sound_ = {};
  }
  // Stops recording, if this does, after anything it is starting. The periods already taken stay
  // readable until the program drops the memory.
  base::Async<bool> leave() {
    auto held = co_await changes_.lock();
    if (!feed_) {
      co_return false;
    }
    ++sessions_;
    arrived_.notify();
    forget();
    (void)co_await service_.settle();
    co_return true;
  }

  microphones::Service &service_;
  std::string program_;
  base::Process payer_;
  // Held while this starts or stops recording.
  base::AsyncMutex changes_;
  std::string identity_;
  std::shared_ptr<Device> device_;
  std::unique_ptr<Feed> feed_;
  Shared sound_;
  uint32_t placeSize_ = 0, frames_ = 0, rate_ = 0;
  uint64_t position_ = 0;
  base::Places<Period, kPlaces> periods_;
  SystemCallError over_ = SystemCallError::kSuccess;
  uint64_t sessions_ = 0;
  bool waiting_ = false, listing_ = false, ended_ = false, left_ = false;
  base::Waiters arrived_;
  rpc::Microphones::Server server_;
};

// A connection from one of the system's programs, which mutes the microphones and sets their level.
class Control : public rpc::MicrophoneControl::Service {
public:
  Control(microphones::Service &service, base::Channel channel)
      : service_(service), server_(service.executor(), std::move(channel), *this) {
    server_.onEnded(
        [](void *self) {
          auto &control = *static_cast<Control *>(self);
          control.ended_ = true;
          control.service_.changed().notify();
        },
        this);
    server_.start();
  }

  bool finished() const { return server_.finished() && server_.idle(); }

  base::rpc::Handled state(StateContext context) override {
    auto since = context.params().getSince();
    if (since == service_.stateGeneration()) {
      if (waiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      waiting_ = true;
      while (!ended_ && (since == service_.stateGeneration())) {
        co_await service_.changed();
      }
      waiting_ = false;
    }
    if (ended_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto results = context.results();
    results.setLevel(service_.level());
    results.setMuted(service_.muted());
    auto programs = service_.programs();
    auto list = results.initPrograms(static_cast<unsigned>(programs.size()));
    for (unsigned index = 0; index < programs.size(); ++index) {
      list.set(index, programs[index].c_str());
    }
    results.setGeneration(service_.stateGeneration());
    context.reply();
  }
  base::rpc::Handled setLevel(SetLevelContext context) override {
    auto level = context.params().getLevel();
    if (!std::isfinite(level)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    service_.changeLevel(std::clamp(level, 0.0, 100.0));
    context.reply();
  }
  base::rpc::Handled setMuted(SetMutedContext context) override {
    service_.changeMuted(context.params().getMuted());
    context.reply();
    co_return;
  }
  base::rpc::Handled toggleMuted(ToggleMutedContext context) override {
    service_.toggleMuted();
    context.reply();
    co_return;
  }
  base::rpc::Handled choose(ChooseContext context) override {
    if (service_.chooseInput(context.params().getIdentity().cStr())) {
      context.reply();
    } else {
      context.fail(SystemCallError::kNotFound);
    }
    co_return;
  }

private:
  microphones::Service &service_;
  bool waiting_ = false, ended_ = false;
  rpc::MicrophoneControl::Server server_;
};

Service::Service(base::Executor &executor)
    : executor_(executor), changed_(executor), settling_(executor), publisher_(executor, *this) {
  openSettings();
  show();
}
Service::~Service() = default;

void Service::connectProgram(base::Channel client, std::string program, base::Process payer) {
  std::erase_if(connections_, [](const auto &connection) { return connection->finished(); });
  connections_.push_back(
      std::make_unique<Connection>(*this, std::move(client), std::move(program), std::move(payer)));
}

void Service::connectControl(base::Channel client) {
  std::erase_if(controls_, [](const auto &control) { return control->finished(); });
  controls_.push_back(std::make_unique<Control>(*this, std::move(client)));
}

bool Service::known() const {
  return devicesKnown_ &&
         std::ranges::all_of(devices_, [](const auto &device) { return device->listed; });
}

std::vector<Listed> Service::microphones() const {
  std::vector<Listed> listed;
  for (const auto &device : devices_) {
    for (const auto &input : device->inputs) {
      auto name = input.name;
      for (unsigned number = 2; std::ranges::find(listed, name, &Listed::name) != listed.end();
           ++number) {
        name = input.name + " " + std::to_string(number);
      }
      listed.push_back({input.identity, std::move(name)});
    }
  }
  return listed;
}

// How well each kind suits a program that names no microphone. A headset was plugged in to be used.
// One over Bluetooth comes last, since headphones play no better than a telephone while it is in
// use.
int rankOf(::AudioInput::InputKind kind) {
  switch (kind) {
  case ::AudioInput::InputKind::USB_HEADSET:
  case ::AudioInput::InputKind::HEADSET:
    return 2;
  case ::AudioInput::InputKind::BLUETOOTH:
    return 0;
  default:
    return 1;
  }
}

// The one the person chose while it is there, and otherwise the first of those that suit best, of a
// device that records.
std::string Service::chosen() const {
  const Device::Input *best = nullptr;
  std::pair<bool, int> most;
  for (const auto &device : devices_) {
    for (const auto &input : device->inputs) {
      if ((input.identity == preferred_) && !device->failed) {
        return input.identity;
      }
      std::pair suits{!device->failed, input.rank};
      if (!best || (suits > most)) {
        best = &input;
        most = suits;
      }
    }
  }
  return best ? best->identity : std::string();
}

std::optional<Target> Service::targetOf(const std::string &identity) const {
  auto find = [this](const std::string &wanted) -> std::optional<Target> {
    for (const auto &device : devices_) {
      for (const auto &input : device->inputs) {
        if (input.identity == wanted) {
          return Target{device, input.identifier};
        }
      }
    }
    return std::nullopt;
  };
  auto named = identity.empty() ? std::nullopt : find(identity);
  return named ? named : find(chosen());
}

std::vector<std::string> Service::programs() const {
  std::vector<std::string> programs;
  for (const auto &connection : connections_) {
    if (connection->wantsSound() && connection->device()) {
      programs.push_back(connection->program());
    }
  }
  return programs;
}

base::Async<bool> Service::settle() {
  auto held = co_await settling_.lock();
  // A device that will not record is passed over, and the programs that wanted it settled again.
  for (bool again = true; std::exchange(again, false);) {
    std::vector<Listener> uses;
    for (const auto &connection : connections_) {
      if (!connection->wantsSound()) {
        continue;
      }
      if (auto target = targetOf(connection->identity()); target && !target->device->failed) {
        auto named = !connection->identity().empty();
        uses.push_back({connection.get(), std::move(*target), named});
      } else {
        connection->soundOver(target ? SystemCallError::kTimedOut : SystemCallError::kCanceled);
      }
    }

    // What each device is to record: what it does now if a program still wants that, and otherwise
    // what the first program wants, one that named its microphone before one that did not.
    for (const auto &device : std::vector(devices_)) {
      const Listener *wanted = nullptr;
      for (const auto &use : uses) {
        if (use.target.device != device) {
          continue;
        }
        auto current = device->recording && (use.target.input == device->input);
        auto had = wanted && device->recording && (wanted->target.input == device->input);
        if (!wanted || (use.named && !wanted->named) ||
            ((use.named == wanted->named) && current && !had)) {
          wanted = &use;
        }
      }
      if (device->recording && (!wanted || (wanted->target.input != device->input))) {
        (void)co_await stop(*device);
      }
      if (wanted && !device->recording && !co_await start(device, wanted->target.input)) {
        device->failed = true;
        again = true;
      }
    }

    // A program may have stopped, and its connection gone, while a device started.
    for (const auto &connection : connections_) {
      auto use = std::ranges::find(uses, connection.get(), &Listener::connection);
      if ((use != uses.end()) && connection->wantsSound() && use->target.device->recording) {
        connection->hear(use->target.device);
      }
    }
  }
  usesChanged();
  co_return true;
}

// Settles once whatever is happening now is done with.
base::Task Service::settleLater() {
  (void)co_await settle();
  settleQueued_ = false;
}

base::Async<bool> Service::start(std::shared_ptr<Device> device, const std::string &input) {
  if (device->gone) {
    co_return false;
  }
  auto request = device->client->startRequest();
  request.setInput(input);
  request.setSampleRate(device->rate);
  request.setPeriodFrames(device->frames);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logWarning("%s would not record from %s (%ld).", device->name.c_str(), input.c_str(),
                     static_cast<long>(answer.status()));
    co_return false;
  }
  device->placeSize = answer.results().getPlaceSize();
  device->places = answer.results().getPlaces();
  device->sound = {};
  device->sound.pages = answer.handles.pages.take();
  device->input = input;
  device->recording = true;
  auto mapped = false;
  try {
    auto size = device->sound.pages.size();
    if ((device->placeSize >= device->frames * kDeviceFrameBytes) &&
        (size_t{device->placeSize} * device->places <= size)) {
      device->sound.map(size, MemoryPermissions::kRead);
      mapped = true;
    }
  } catch (const std::exception &thrown) {
    base::logError("The sound of %s could not be mapped: %s.", device->name.c_str(), thrown.what());
  }
  if (!mapped) {
    (void)co_await stop(*device);
    co_return false;
  }
  executor_.spawn(pull(device, ++device->runs));
  co_return true;
}

base::Async<bool> Service::stop(Device &device) {
  device.recording = false;
  ++device.runs;
  if (!device.gone) {
    (void)co_await device.client->stopRequest().send();
  }
  device.sound = {};
  co_return true;
}

// Takes each period the device has and gives it to every program that hears it. Sound the device
// lost is silence to them, so what follows is not early, unless there is more than a second of it.
base::Task Service::pull(std::shared_ptr<Device> device, uint64_t run) {
  auto status = SystemCallError::kSuccess;
  uint64_t expected = 0;
  std::vector<uint8_t> silence;
  auto give = [&](std::span<const uint8_t> stereo, uint64_t end) {
    for (const auto &connection : connections_) {
      if (connection->wantsSound() && (connection->device() == device)) {
        connection->sound(stereo, end, muted_);
      }
    }
  };
  while (device->runs == run) {
    auto taken = co_await device->client->nextRequest().send();
    if (device->runs != run) {
      break;
    }
    if (!taken.ok()) {
      status = taken.status();
      break;
    }
    auto period = taken.results();
    auto frames = period.getFrames();
    if ((period.getPlace() >= device->places) || !frames ||
        (size_t{frames} * kDeviceFrameBytes > device->placeSize)) {
      status = SystemCallError::kUnexpected;
      break;
    }
    auto lost = period.getPosition() - std::min(period.getPosition(), expected);
    expected = period.getPosition() + frames;
    if (lost > device->rate) {
      for (const auto &connection : connections_) {
        if (connection->wantsSound() && (connection->device() == device)) {
          connection->lost(static_cast<double>(lost) / device->rate);
        }
      }
    } else {
      silence.resize(size_t{frames} * kDeviceFrameBytes);
      for (; lost; lost -= std::min<uint64_t>(lost, frames)) {
        auto some = std::min<uint64_t>(lost, frames);
        give(std::span(silence).first(some * kDeviceFrameBytes),
             period.getTime() - (lost - some) * 1'000'000 / device->rate);
      }
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    give({device->sound.memory + size_t{period.getPlace()} * device->placeSize,
          size_t{frames} * kDeviceFrameBytes},
         period.getTime() + uint64_t{frames} * 1'000'000 / device->rate);
  }
  if (device->runs != run) {
    co_return;
  }

  // It ended by itself, and its programs move to another device, if there is one.
  base::logWarning("%s stopped recording (%ld).", device->name.c_str(), static_cast<long>(status));
  {
    auto held = co_await settling_.lock();
    if (device->runs != run) {
      co_return;
    }
    (void)co_await stop(*device);
    device->failed = true;
  }
  (void)co_await settle();
}

// Follows the audio-input class: each device that appears is opened once, over a connection kept
// until it goes.
base::Task Service::follow() {
  auto opened = co_await base::openService(executor_, "devices");
  if (!opened.ok()) {
    base::logError("The device registry could not be reached (%ld), so there are no microphones.",
                   static_cast<long>(opened.status()));
    devicesKnown_ = true;
    changed_.notify();
    co_return;
  }
  registryTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                           rpc::DeviceRegistry::kInterfaceId);
  registry_ = std::make_unique<rpc::DeviceRegistry::Client>(*registryTransport_);
  registryTransport_->start();
  uint64_t generation = 0;
  for (;;) {
    auto watch = registry_->watchRequest();
    watch.setClass("audio-input");
    watch.setGeneration(generation);
    auto watched = co_await watch.send();
    if (!watched.ok()) {
      base::logError("Watching the microphones failed (%ld).", static_cast<long>(watched.status()));
      devicesKnown_ = true;
      changed_.notify();
      co_return;
    }
    generation = watched.results().getGeneration();
    for (auto name : watched.results().getDevices()) {
      if (std::ranges::any_of(devices_,
                              [&](const auto &device) { return device->name == name.cStr(); })) {
        continue;
      }
      auto device = std::make_shared<Device>();
      device->name = name.cStr();
      // In Device Manager's order, which the list has too.
      auto after = std::ranges::find_if(
          devices_, [&](const auto &each) { return each->name > device->name; });
      devices_.insert(after, device);
      executor_.spawn(followInputs(device));
    }
    devicesKnown_ = true;
    changed_.notify();
  }
}

// Opens a device, asks what it records, and follows its inputs until its connection closes.
base::Task Service::followInputs(std::shared_ptr<Device> device) {
  auto open = registry_->openRequest();
  open.setName(device->name.c_str());
  auto reached = co_await open.send();
  auto status = reached.status();
  if (reached.ok()) {
    device->transport = std::make_unique<base::rpc::Client>(
        executor_, reached.handles.device.take(), rpc::AudioInput::kInterfaceId);
    device->client = std::make_unique<rpc::AudioInput::Client>(*device->transport);
    device->transport->start();
    auto info = co_await device->client->infoRequest().send();
    status = info.status();
    if (info.ok()) {
      for (auto rate : info.results().getSampleRates()) {
        if (!device->rate || (rate == kPreferredRate)) {
          device->rate = rate;
        }
      }
      device->frames = std::clamp(
          device->rate / kPeriodsASecond, info.results().getMinPeriodFrames(),
          std::max(info.results().getMinPeriodFrames(), info.results().getMaxPeriodFrames()));
      if ((device->rate < kLowestRate) || (device->rate > kHighestRate)) {
        status = SystemCallError::kInvalid;
      }
    }
  }
  if (status != SystemCallError::kSuccess) {
    base::logWarning("%s could not be used (%ld).", device->name.c_str(),
                     static_cast<long>(status));
  }
  uint32_t since = 0;
  while (status == SystemCallError::kSuccess) {
    auto request = device->client->inputsRequest();
    request.setSince(since);
    auto answered = co_await request.send();
    status = answered.status();
    if (!answered.ok()) {
      break;
    }
    since = answered.results().getGeneration();
    device->inputs.clear();
    for (auto input : answered.results().getInputs()) {
      device->inputs.push_back({input.getIdentifier().cStr(), input.getName().cStr(),
                                input.getIdentity().cStr(), rankOf(input.getKind())});
      base::logInfo("%s has \"%s\" (%s).", device->name.c_str(), input.getName().cStr(),
                    input.getIdentity().cStr());
    }
    device->failed = false;
    device->listed = true;
    inputsChanged();
  }
  base::logInfo("%s is gone.", device->name.c_str());
  device->gone = device->listed = true;
  device->inputs.clear();
  ++device->runs;
  device->recording = false;
  device->sound = {};
  std::erase(devices_, device);
  inputsChanged();
  if (device->transport) {
    device->transport->stop();
  }
}

void Service::inputsChanged() {
  // Zero stays an immediate read, also once the count wraps.
  if (!++generation_) {
    ++generation_;
  }
  changed_.notify();
  show();
  if (!std::exchange(settleQueued_, true)) {
    executor_.spawn(settleLater());
  }
}

void Service::stateChanged() {
  if (!++stateGeneration_) {
    ++stateGeneration_;
  }
  changed_.notify();
  show();
}

void Service::changeLevel(double level) {
  if (level != level_) {
    level_ = level;
    keep("level", settings::Value(level));
    stateChanged();
  }
}

void Service::changeMuted(bool muted) {
  if (muted != muted_) {
    muted_ = muted;
    keep("muted", settings::Value(muted));
    stateChanged();
  }
}

bool Service::chooseInput(const std::string &identity) {
  auto listed = microphones();
  if (std::ranges::find(listed, identity, &Listed::identity) == listed.end()) {
    return false;
  }
  if (identity != preferred_) {
    preferred_ = identity;
    keep("input", settings::Value(identity));
    inputsChanged();
  }
  return true;
}

// Shows the icon for a while whatever it leaves, as the bar gives a notice only beside one.
void Service::toggleMuted() {
  toggled_ = true;
  executor_.spawn(forgetToggle(++toggles_));
  changeMuted(!muted_);
  publisher_.announce();
}

base::Task Service::forgetToggle(uint64_t toggle) {
  auto timer = base::Timer::create();
  timer.setAfter(kLinger);
  (void)co_await base::Awaitable(executor_, timer.handle());
  if (toggle == toggles_) {
    toggled_ = false;
    show();
  }
}

void Service::usesChanged() {
  auto programs = this->programs();
  if (programs == programs_) {
    return;
  }
  for (const auto &program : programs) {
    if (std::ranges::find(programs_, program) == programs_.end()) {
      base::logInfo("%s records.", program.c_str());
    }
  }
  for (const auto &program : programs_) {
    if (std::ranges::find(programs, program) == programs.end()) {
      base::logInfo("%s no longer records.", program.c_str());
    }
  }
  ++useChanges_;
  if (programs.empty()) {
    last_ = std::move(programs_);
    executor_.spawn(linger(useChanges_));
  } else {
    last_.clear();
  }
  programs_ = std::move(programs);
  if (!std::exchange(holding_, true)) {
    executor_.spawn(hold());
  }
  stateChanged();
}

base::Task Service::linger(uint64_t use) {
  auto timer = base::Timer::create();
  timer.setAfter(kLinger);
  (void)co_await base::Awaitable(executor_, timer.handle());
  if (use == useChanges_) {
    last_.clear();
    show();
  }
}

void Service::show() {
  publisher_.publish(
      stateOf({programs_, last_, toggled_, level_, muted_, microphones(), chosen()}));
}

void Service::openSettings() {
  settings::Diagnostic error;
  settings_ = settings::domain::open({}, "system.microphone", error);
  if (!settings_ || !error.message.empty()) {
    base::logWarning("The microphone settings could not be read: %s.", error.format().c_str());
  }
  if (!settings_) {
    return;
  }
  auto level = [this](const settings::Value *value) {
    auto now = value && value->isNumber() ? value->asNumber() : 50.0;
    if (now != level_) {
      level_ = now;
      stateChanged();
    }
  };
  auto muted = [this](const settings::Value *value) {
    auto now = value && value->isBoolean() && value->asBoolean();
    if (now != muted_) {
      muted_ = now;
      stateChanged();
    }
  };
  auto input = [this](const settings::Value *value) {
    auto now = value && value->isString() ? value->asString() : std::string();
    if (now != preferred_) {
      preferred_ = std::move(now);
      inputsChanged();
    }
  };
  auto follow = [this](const char *key, auto apply) {
    apply(settings_->get(key));
    settings_->subscribe(key, [apply](std::string_view, const settings::Value *,
                                      const settings::Value *after) { apply(after); });
  };
  follow("level", level);
  follow("muted", muted);
  follow("input", input);
  settingsWatcher_ = std::make_unique<settings::Watcher>(
      executor_, *settings_, settings::Roots{}, "system.microphone",
      [](const settings::Diagnostic &error) {
        base::logWarning("The microphone settings were not applied: %s.", error.format().c_str());
      });
}

void Service::keep(const char *key, settings::Value value) {
  if (!settings_) {
    return;
  }
  settings::Diagnostic error;
  if (!settings_->set(key, std::move(value), error)) {
    base::logWarning("The microphone settings could not be changed: %s.", error.format().c_str());
    return;
  }
  // Setting the timer again while the task waits moves its deadline, so a dragged slider is saved
  // once.
  if (!saveTimer_.valid()) {
    saveTimer_ = base::Timer::create();
  }
  saveTimer_.setAfter(std::chrono::seconds(1));
  if (!std::exchange(saving_, true)) {
    executor_.spawn(save());
  }
}

base::Task Service::save() {
  (void)co_await base::Awaitable(executor_, saveTimer_.handle());
  saving_ = false;
  settings::Diagnostic error;
  if (!settings_->save(error)) {
    base::logWarning("The microphone settings could not be saved: %s.", error.format().c_str());
  }
}

// Keeps the machine awake while a program records, a new hold taken before the last goes as the
// programs change.
base::Task Service::hold() {
  for (;;) {
    auto wanted =
        programs_.empty() ? std::string() : "recording sound for " + bar::programNames(programs_);
    // Within the longest reason Power takes (services/power/holds.h).
    constexpr size_t kLongestReason = 160;
    if (wanted.size() > kLongestReason) {
      wanted = "recording sound";
    }
    if (wanted == held_) {
      break;
    }
    auto taken = wanted.empty() ? base::Event() : co_await takeHold(wanted);
    hold_ = std::move(taken);
    held_ = std::move(wanted);
  }
  holding_ = false;
}

base::Async<base::Event> Service::takeHold(std::string reason) {
  // The Power service restarts if it ends, and is opened again here.
  if (power_ && base::connectionLost(*powerTransport_)) {
    power_ = nullptr;
    powerTransport_ = nullptr;
  }
  if (!power_) {
    auto opened = co_await base::openService(executor_, "power.hold");
    if (!opened.ok()) {
      base::logWarning("Could not reach power.hold (%ld); recording will not keep the machine "
                       "awake.",
                       static_cast<long>(opened.status()));
      co_return base::Event();
    }
    powerTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                          rpc::PowerHold::kInterfaceId);
    power_ = std::make_unique<rpc::PowerHold::Client>(*powerTransport_);
    powerTransport_->start();
  }
  auto request = power_->holdRequest();
  request.setKind(::HoldKind::MACHINE);
  request.setReason(reason);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    base::logWarning("Holding the machine awake to record failed with %ld.",
                     static_cast<long>(answered.status()));
    co_return base::Event();
  }
  co_return answered.handles.hold.take();
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  explicit ProviderImplementation(microphones::Service &service) : service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto params = context.params();
    std::string name = params.getService().cStr();
    auto client = context.paramHandles.client.take();
    if (name == "bar.microphone") {
      service_.connectItem(std::move(client));
    } else if (name == "microphone.control") {
      service_.connectControl(std::move(client));
    } else {
      service_.connectProgram(std::move(client), params.getApplication().cStr(),
                              context.paramHandles.payer.take());
    }

    // The devices are followed once the first connection is answered, since nothing here calls out
    // before then.
    context.reply();
    service_.begin();
    co_return;
  }

private:
  microphones::Service &service_;
};
} // namespace
} // namespace desktop::microphones

int main(int, char *[], char *[]) {
  using namespace desktop;
  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    microphones::Service service(executor);
    microphones::ProviderImplementation provided(service);
    rpc::Provider::Server server(executor, base::Channel(provider), provided);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The microphone service stopped: %s.", thrown.what());
    return 1;
  }

  base::logError("Executor returned unexpectedly.");
  return 1;
}
