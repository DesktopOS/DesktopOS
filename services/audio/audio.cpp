/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application PCM playback and mixing
 **********************************************************/
#include "mixer.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cassert>
#include <cmath>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <utility>

namespace desktop::audio {
namespace {
constexpr uint32_t kFrames = 1024, kBuffers = 8, kStride = 4096, kStreams = 32;
constexpr size_t kPoolSize = size_t{kBuffers} * kStride;

// Broadcast notifications on the service's single executor. Predicates live in the caller;
// notifications only cause them to be checked again.
class Changed {
public:
  explicit Changed(base::Executor &executor) : executor_(executor) {}
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> waiter) {
    assert(count_ < waiters_.size());
    waiters_[count_++] = waiter;
  }
  void await_resume() const noexcept {}
  void notify() {
    for (size_t index = 0; index < count_; ++index) {
      executor_.ready(waiters_[index]);
    }
    count_ = 0;
  }

private:
  base::Executor &executor_;
  // Eight input submissions plus one drain, or one serialized device-cleanup waiter.
  std::array<std::coroutine_handle<>, kBuffers + 1> waiters_{};
  size_t count_ = 0;
};

class Stream;
// The service, which also serves the bar's volume (library/bar/README.md): the speaker, its
// tooltip, and a slider with Mute below it.
class Audio : public rpc::Provider::Service, public bar::Actions {
public:
  Audio(base::Executor &executor, base::Channel registry);
  base::rpc::Handled connect(ConnectContext context) override;
  // The bar's slider and Mute, which change the volume as setMasterVolume and setMasterMuted do.
  void setLevel(double percent) override;
  void setToggle(std::string toggle, bool on) override;
  // Shows on the bar what the keys left: stepMasterVolume and toggleMasterMuted are theirs.
  void announce() { volumeItem_.announce(); }
  void showVolume();
  base::Async<SystemCallError> prepare();
  base::Task pump();
  size_t streamCount() const;
  void setVolume(double percent);
  void setMuted(bool muted);
  // Sets and unmutes, saving what changed, as the RPC controls do.
  void adjustVolume(double percent);
  void keep(const char *key, settings::Value value);
  base::Task saveVolume();
  double volume = 100;
  bool muted = false;
  uint32_t volumeGeneration = 1;

  base::Executor &executor;
  base::AsyncMutex controls;
  Changed changed;
  uint32_t rate = 0, frames = 0, depth = 0;
  uint64_t queued = 0, consumed = 0;
  bool pumping = false;

private:
  void advance();
  struct Caller {
    std::unique_ptr<Stream> stream;
    std::unique_ptr<rpc::Audio::Server> server;
  };
  std::vector<std::unique_ptr<Caller>> callers_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::unique_ptr<base::rpc::Client> outputTransport_;
  std::unique_ptr<rpc::AudioOutput::Client> output_;
  base::Pageset outputPages_;
  base::Vmar outputMapping_;
  uint8_t *pcm_ = nullptr;
  size_t outputSize_ = 0;
  std::unique_ptr<settings::Store> settings_;
  base::Timer saveTimer_;
  bool saving_ = false;
  // Destroy the watcher before its store.
  std::unique_ptr<settings::Watcher> settingsWatcher_;
  bar::Publisher volumeItem_{executor, *this};
};

class Stream : public rpc::Audio::Service {
public:
  explicit Stream(Audio &audio)
      : audio(audio), changed(audio.executor), volumeChanged(audio.executor) {}
  struct Slot {
    uint64_t lease = 0;
    bool held = false, submitted = false, mixed = false;
  };
  SystemCallError ready() const {
    return ended || canceled ? SystemCallError::kCanceled
           : configured      ? SystemCallError::kSuccess
                             : SystemCallError::kNotReady;
  }
  void cancel() {
    if (configured) {
      source->clear();
      // Only service-owned ordinary memory is shared; no physical-memory authority is required.
      pages.revoke();
      mapping = {};
      pages = {};
      configured = false;
    }
    canceled = true;
    for (auto &slot : slots) {
      slot.held = false;
    }
    changed.notify();
  }
  static void disconnected(void *state) {
    auto &stream = *static_cast<Stream *>(state);
    stream.ended = true;
    stream.cancel();
    stream.volumeChanged.notify();
  }
  base::rpc::Handled configure(ConfigureContext context) override {
    auto held = co_await audio.controls.lock();
    if (ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (configured || submitting || draining || audio.streamCount() >= kStreams) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto rate = context.params().getSampleRate(), channels = context.params().getChannels();
    if (rate < 8000 || rate > 192000 || (channels != 1 && channels != 2)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    try {
      auto pool = base::Pageset::create(kPoolSize, kPagesetRevocable);
      pool.alloc(0, kPoolSize);
      auto shared =
          pool.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                         PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite);
      auto reservation = base::Vmar::reserve(kCurrentAddressSpace, kPoolSize);
      auto *samples =
          reinterpret_cast<uint8_t *>(reservation.map(pool, kPoolSize, MemoryPermissions::kRead));
      auto status = co_await audio.prepare();
      if (ended || status != SystemCallError::kSuccess) {
        if (!audio.pumping && audio.rate) {
          audio.pumping = true;
          audio.executor.spawn(audio.pump());
        }
        context.fail(ended ? SystemCallError::kCanceled : status);
        co_return;
      }
      auto input = std::make_unique<Source>(rate, channels, audio.rate);
      pages = std::move(pool);
      mapping = std::move(reservation);
      pcm = samples;
      source = std::move(input);
      slots = {};
      configured = true;
      canceled = false;
      lastMixed = 0;
      context.handles.pages = std::move(shared);
      context.results().setMaxFrames(kFrames);
      context.results().setQueueBuffers(kBuffers);
      context.results().setOutputRate(audio.rate);
      context.results().setOutputPeriodFrames(audio.frames);
      if (context.reply() != SystemCallError::kSuccess) {
        cancel();
      }
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
    }
    // prepare owns a configured device even if the caller went away or allocation failed.
    if (!audio.pumping && audio.rate) {
      audio.pumping = true;
      audio.executor.spawn(audio.pump());
    }
  }
  base::rpc::Handled acquire(AcquireContext context) override {
    auto status = ready();
    if (status != SystemCallError::kSuccess || draining) {
      context.fail(status == SystemCallError::kSuccess ? SystemCallError::kNotReady : status);
      co_return;
    }
    for (uint32_t index = 0; index < kBuffers; ++index) {
      auto &slot = slots[index];
      if (slot.held || slot.submitted) {
        continue;
      }
      if (nextLease == UINT64_MAX) {
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      slot.lease = ++nextLease;
      slot.held = true;
      slot.mixed = false;
      context.results().setBuffer(index);
      context.results().setLease(slot.lease);
      context.results().setOffset(uint64_t{index} * kStride);
      context.results().setCapacityFrames(kFrames);
      context.reply();
      co_return;
    }
    context.fail(SystemCallError::kNotReady);
  }
  bool valid(uint32_t buffer, uint64_t lease) const {
    return buffer < kBuffers && slots[buffer].held && slots[buffer].lease == lease;
  }
  base::rpc::Handled submit(SubmitContext context) override {
    auto status = ready();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    auto buffer = context.params().getBuffer();
    if (!valid(buffer, context.params().getLease())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto &slot = slots[buffer];
    slot.held = false;
    auto frames = context.params().getFrames();
    if (!frames || frames > kFrames || draining) {
      context.fail(draining ? SystemCallError::kNotReady : SystemCallError::kInvalid);
      co_return;
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    source->enqueue({pcm + size_t{buffer} * kStride, frames, buffer});
    struct Submission {
      Submission(Stream &stream, Slot &slot) : stream(stream), slot(slot) {
        slot.submitted = true;
        ++stream.submitting;
      }
      ~Submission() {
        slot.submitted = false;
        --stream.submitting;
      }
      Stream &stream;
      Slot &slot;
    } submission(*this, slot);
    while (configured && !slot.mixed) {
      co_await changed;
    }
    if (!configured) {
      context.fail(SystemCallError::kCanceled);
    } else {
      context.reply();
    }
  }
  base::rpc::Handled discard(DiscardContext context) override {
    auto status = ready();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
    } else if (!valid(context.params().getBuffer(), context.params().getLease())) {
      context.fail(SystemCallError::kInvalid);
    } else {
      slots[context.params().getBuffer()].held = false;
      context.reply();
    }
    co_return;
  }
  base::rpc::Handled volume(VolumeContext context) override {
    auto status = ready();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
    } else if (context.params().getGain() > 65536) {
      context.fail(SystemCallError::kInvalid);
    } else {
      source->gain(context.params().getGain());
      context.reply();
    }
    co_return;
  }
  base::rpc::Handled masterVolume(MasterVolumeContext context) override {
    if (context.params().getSince() == audio.volumeGeneration) {
      if (volumeWaiting) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      volumeWaiting = true;
      while (!ended && context.params().getSince() == audio.volumeGeneration) {
        co_await volumeChanged;
      }
      volumeWaiting = false;
    }
    if (ended) {
      context.fail(SystemCallError::kCanceled);
    } else {
      context.results().setPercent(audio.volume);
      context.results().setMuted(audio.muted);
      context.results().setGeneration(audio.volumeGeneration);
      context.reply();
    }
  }
  base::rpc::Handled setMasterVolume(SetMasterVolumeContext context) override {
    auto percent = context.params().getPercent();
    if (!std::isfinite(percent)) {
      context.fail(SystemCallError::kInvalid);
    } else {
      audio.adjustVolume(std::clamp(percent, 0.0, 100.0));
      context.reply();
    }
    co_return;
  }
  base::rpc::Handled stepMasterVolume(StepMasterVolumeContext context) override {
    // Treat a value within rounding slack of a step as on it, as the brightness keys do.
    constexpr double kStep = 10, kSlack = 1e-6;
    auto steps = audio.volume / kStep;
    auto next =
        context.params().getUp() ? std::floor(steps + kSlack) + 1 : std::ceil(steps - kSlack) - 1;
    audio.adjustVolume(std::clamp(next * kStep, 0.0, 100.0));
    audio.announce();
    context.reply();
    co_return;
  }
  base::rpc::Handled setMasterMuted(SetMasterMutedContext context) override {
    auto muted = context.params().getMuted();
    if (muted != audio.muted) {
      audio.setMuted(muted);
      audio.keep("muted", settings::Value(muted));
    }
    context.reply();
    co_return;
  }
  base::rpc::Handled toggleMasterMuted(ToggleMasterMutedContext context) override {
    audio.setMuted(!audio.muted);
    audio.keep("muted", settings::Value(audio.muted));
    audio.announce();
    context.reply();
    co_return;
  }
  base::rpc::Handled drain(DrainContext context) override {
    auto status = ready();
    if (status != SystemCallError::kSuccess || draining) {
      context.fail(status == SystemCallError::kSuccess ? SystemCallError::kNotReady : status);
      co_return;
    }
    struct Drain {
      explicit Drain(bool &draining) : draining(draining) { draining = true; }
      ~Drain() { draining = false; }
      bool &draining;
    } drain(draining);
    while (configured && (!source->empty() || audio.consumed < lastMixed)) {
      co_await changed;
    }
    if (configured) {
      context.reply();
    } else {
      context.fail(SystemCallError::kCanceled);
    }
  }
  base::rpc::Handled stop(StopContext context) override {
    auto status = ready();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
    } else {
      cancel();
      context.reply();
    }
    co_return;
  }
  Audio &audio;
  Changed changed, volumeChanged;
  bool volumeWaiting = false;
  base::Pageset pages;
  base::Vmar mapping;
  const uint8_t *pcm = nullptr;
  std::unique_ptr<Source> source;
  std::array<Slot, kBuffers> slots{};
  uint64_t nextLease = 0, lastMixed = 0;
  unsigned submitting = 0;
  bool configured = false, ended = false, canceled = false, draining = false;
};

Audio::Audio(base::Executor &executor, base::Channel registry)
    : executor(executor), controls(executor), changed(executor),
      registryTransport_(executor, std::move(registry), rpc::ServiceRegistry::kInterfaceId),
      registry_(registryTransport_) {
  registryTransport_.start();
  settings::Diagnostic error;
  settings_ = settings::domain::open({}, "system.audio", error);
  if (!settings_ || !error.message.empty()) {
    base::logWarning("The audio settings could not be read: %s.", error.format().c_str());
  }
  if (settings_) {
    auto apply = [this](const settings::Value *value) {
      setVolume(value && value->isNumber() ? value->asNumber() : 100.0);
    };
    auto applyMuted = [this](const settings::Value *value) {
      setMuted(value && value->isBoolean() && value->asBoolean());
    };
    apply(settings_->get("volume"));
    applyMuted(settings_->get("muted"));
    settings_->subscribe("volume", [apply](std::string_view, const settings::Value *,
                                           const settings::Value *after) { apply(after); });
    settings_->subscribe("muted",
                         [applyMuted](std::string_view, const settings::Value *,
                                      const settings::Value *after) { applyMuted(after); });
    settingsWatcher_ = std::make_unique<settings::Watcher>(
        executor, *settings_, settings::Roots{}, "system.audio",
        [](const settings::Diagnostic &error) {
          base::logWarning("The audio settings were not applied: %s.", error.format().c_str());
        });
  }
  showVolume();
}
void Audio::setVolume(double percent) {
  if (volume == percent) {
    return;
  }
  volume = percent;
  advance();
}
void Audio::setMuted(bool now) {
  if (muted == now) {
    return;
  }
  muted = now;
  advance();
}
void Audio::adjustVolume(double percent) {
  if (percent != volume) {
    setVolume(percent);
    keep("volume", settings::Value(percent));
  }
  if (muted) {
    setMuted(false);
    keep("muted", settings::Value(false));
  }
}
void Audio::advance() {
  // Keep zero reserved for an immediate read, including after generation wraparound.
  if (!++volumeGeneration) {
    ++volumeGeneration;
  }
  for (auto &caller : callers_) {
    caller->stream->volumeChanged.notify();
  }
  showVolume();
}
void Audio::showVolume() {
  // Shown once the service runs, whether or not there is an output device. Muting keeps the
  // volume, which the slider goes on showing and unmuting restores.
  auto percent = std::to_string(std::lround(volume)) + "%";
  bar::State state;
  state.shown = true;
  state.name = "Volume";
  state.icon.picture = muted ? bar::Picture::VolumeMuted : bar::Picture::Volume;
  state.tooltip = "Volume: " + percent + (muted ? " (muted)" : "");
  state.popup = bar::Popup::Level;
  state.level = {"Volume", volume, 0, 100, 1, 10, "%", {{"mute", "Mute", muted, true}}};
  state.notice = {muted ? 0.0f : static_cast<float>(volume / 100), muted ? "Muted" : percent};
  volumeItem_.publish(std::move(state));
}
void Audio::setLevel(double percent) { adjustVolume(percent); }
void Audio::setToggle(std::string, bool on) {
  if (on != muted) {
    setMuted(on);
    keep("muted", settings::Value(on));
  }
}
void Audio::keep(const char *key, settings::Value value) {
  if (!settings_) {
    return;
  }
  settings::Diagnostic error;
  if (!settings_->set(key, std::move(value), error)) {
    base::logWarning("The volume could not be changed in settings: %s.", error.format().c_str());
    return;
  }
  try {
    if (!saveTimer_.valid()) {
      saveTimer_ = base::Timer::create();
    }
    // Rearming moves the deadline of the outstanding wait.
    saveTimer_.setAfter(std::chrono::microseconds(1'000'000));
    if (!saving_) {
      saving_ = true;
      executor.spawn(saveVolume());
    }
  } catch (const std::exception &thrown) {
    base::logWarning("Could not arm the volume settings timer: %s.", thrown.what());
  }
}
base::Task Audio::saveVolume() {
  auto status = co_await base::Awaitable(executor, saveTimer_.handle());
  saving_ = false;
  if (status != SystemCallError::kSuccess) {
    base::logWarning("Waiting to save the volume failed: %ld.", static_cast<long>(status));
    co_return;
  }
  settings::Diagnostic error;
  if (!settings_->save(error)) {
    base::logWarning("The volume could not be saved: %s.", error.format().c_str());
  }
}
size_t Audio::streamCount() const {
  size_t count = 0;
  for (auto &caller : callers_) {
    count += caller->stream->configured;
  }
  return count;
}
base::rpc::Handled Audio::connect(ConnectContext context) {
  base::Channel client = context.paramHandles.client.take();
  if (context.params().getService() == "bar.volume") {
    volumeItem_.connect(std::move(client));
    context.reply();
    co_return;
  }
  // Callers that have gone, with no call still being answered.
  std::erase_if(callers_, [](const auto &caller) {
    return caller->server->finished() && caller->server->idle();
  });
  // Bound idle connections as well as configured streams.
  if (callers_.size() >= kStreams) {
    context.fail(SystemCallError::kNotReady);
    co_return;
  }
  auto caller = std::make_unique<Caller>();
  caller->stream = std::make_unique<Stream>(*this);
  caller->server =
      std::make_unique<rpc::Audio::Server>(executor, std::move(client), *caller->stream);
  caller->server->onEnded(Stream::disconnected, caller->stream.get());
  caller->server->start();
  callers_.push_back(std::move(caller));
  context.reply();
}
base::Async<SystemCallError> Audio::prepare() {
  // The last stop may have left the pump retiring device submissions. Do not reconfigure until
  // STOP/RELEASE and every cancellation reply have completed.
  while (pumping && !streamCount()) {
    co_await changed;
  }
  if (pumping) {
    co_return SystemCallError::kSuccess;
  }
  auto request = registry_.openRequest();
  request.setName("devices");
  auto opened = co_await request.send();
  if (!opened.ok()) {
    co_return opened.status();
  }
  base::Channel devicesChannel = opened.handles.service.take();
  base::rpc::Client devicesTransport(executor, std::move(devicesChannel),
                                     rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(devicesTransport);
  devicesTransport.start();
  auto reach = [&]() -> base::Async<SystemCallError> {
    auto list = devices.listRequest();
    list.setClass("audio-output");
    auto listed = co_await list.send();
    if (!listed.ok()) {
      co_return listed.status();
    }
    if (!listed.results().getDevices().size()) {
      co_return SystemCallError::kNotFound;
    }
    auto open = devices.openRequest();
    open.setName(listed.results().getDevices()[0]);
    auto device = co_await open.send();
    if (!device.ok()) {
      co_return device.status();
    }
    outputTransport_ = std::make_unique<base::rpc::Client>(executor, device.handles.device.take(),
                                                           rpc::AudioOutput::kInterfaceId);
    output_ = std::make_unique<rpc::AudioOutput::Client>(*outputTransport_);
    outputTransport_->start();
    auto info = co_await output_->infoRequest().send();
    if (!info.ok()) {
      co_return info.status();
    }
    if (!info.results().getSampleRates().size()) {
      co_return SystemCallError::kNotFound;
    }
    auto selected = info.results().getSampleRates()[0];
    for (auto supported : info.results().getSampleRates()) {
      if (supported == 48000) {
        selected = supported;
      }
    }
    frames = std::min(kFrames, info.results().getMaxPeriodFrames());
    depth = std::min(4u, info.results().getQueuePeriods());
    if (selected < 8000 || selected > 192000 || !info.results().getMinPeriodFrames() ||
        frames < info.results().getMinPeriodFrames() || !depth) {
      co_return SystemCallError::kInvalid;
    }
    auto configure = output_->configureRequest();
    configure.setSampleRate(selected);
    configure.setPeriodFrames(frames);
    auto configured = co_await configure.send();
    if (!configured.ok()) {
      co_return configured.status();
    }
    outputPages_ = configured.handles.pages.take();
    SystemCallError status = SystemCallError::kSuccess;
    try {
      outputSize_ = outputPages_.size();
      if (!outputSize_) {
        status = SystemCallError::kInvalid;
      } else {
        outputMapping_ = base::Vmar::reserve(kCurrentAddressSpace, outputSize_);
        pcm_ = reinterpret_cast<uint8_t *>(
            outputMapping_.map(outputPages_, outputSize_, MemoryPermissions::kReadWrite));
      }
    } catch (const std::exception &thrown) {
      status = base::errorOf(thrown);
    }
    if (status != SystemCallError::kSuccess) {
      co_await output_->stopRequest().send();
      outputMapping_ = {};
      outputPages_ = {};
      co_return status;
    }
    rate = selected;
    queued = consumed = 0;
    co_return SystemCallError::kSuccess;
  };
  auto status = co_await reach();
  devicesTransport.stop();
  if (status != SystemCallError::kSuccess) {
    if (outputTransport_) {
      outputTransport_->stop();
    }
    output_.reset();
    outputTransport_.reset();
  }
  co_return status;
}
base::Task Audio::pump() {
  std::deque<rpc::AudioOutput::SubmitSend> pending;
  auto enqueue = [&]() -> base::Async<SystemCallError> {
    auto acquired = co_await output_->acquireRequest().send();
    if (!acquired.ok()) {
      co_return acquired.status();
    }
    auto lease = acquired.results();
    auto offset = lease.getOffset();
    if (lease.getCapacityFrames() < frames || offset > outputSize_ ||
        uint64_t{frames} * 4 > outputSize_ - offset) {
      co_return SystemCallError::kInvalid;
    }
    std::array<Source *, kStreams> sources{};
    size_t count = 0;
    for (auto &caller : callers_) {
      auto &stream = *caller->stream;
      if (!stream.configured) {
        continue;
      }
      // A source can retain filter output after its last input buffer has been released. Track
      // every period through that tail so drain waits for its device consumption as well.
      if (!stream.source->empty()) {
        stream.lastMixed = queued + 1;
      }
      sources[count++] = stream.source.get();
    }
    render(std::span(sources).first(count), {pcm_ + offset, size_t{frames} * 4},
           muted ? 0 : static_cast<uint32_t>(std::lround(volume * 65536.0 / 100.0)));
    std::atomic_thread_fence(std::memory_order_release);
    auto submit = output_->submitRequest();
    submit.setBuffer(lease.getBuffer());
    submit.setLease(lease.getLease());
    submit.setFrames(frames);
    pending.push_back(submit.send());
    ++queued;
    for (auto &caller : callers_) {
      auto &stream = *caller->stream;
      if (!stream.configured) {
        continue;
      }
      for (auto buffer : stream.source->completed) {
        stream.slots[buffer].mixed = true;
      }
      stream.source->completed.clear();
      stream.changed.notify();
    }
    co_return SystemCallError::kSuccess;
  };
  SystemCallError status = SystemCallError::kSuccess;
  try {
    for (uint32_t period = 0; period < depth && streamCount(); ++period) {
      status = co_await enqueue();
      if (status != SystemCallError::kSuccess) {
        break;
      }
    }
    if (!pending.empty() && status == SystemCallError::kSuccess) {
      status = (co_await output_->startRequest().send()).status();
    }
    while (streamCount() && status == SystemCallError::kSuccess) {
      auto reply = co_await pending.front();
      pending.pop_front();
      status = reply.status();
      if (status != SystemCallError::kSuccess) {
        break;
      }
      ++consumed;
      for (auto &caller : callers_) {
        caller->stream->changed.notify();
      }
      if (streamCount()) {
        status = co_await enqueue();
      }
    }
  } catch (const std::exception &thrown) {
    status = base::errorOf(thrown);
  }
  if (status != SystemCallError::kSuccess) {
    base::logWarning("Audio output failed: %ld.", static_cast<long>(status));
    for (auto &caller : callers_) {
      caller->stream->cancel();
    }
  }
  co_await output_->stopRequest().send();
  while (!pending.empty()) {
    co_await pending.front();
    pending.pop_front();
  }
  outputMapping_ = {};
  outputPages_ = {};
  outputTransport_->stop();
  output_.reset();
  outputTransport_.reset();
  pcm_ = nullptr;
  rate = 0;
  pumping = false;
  changed.notify();
}
} // namespace
} // namespace desktop::audio

int main(int, char *[], char *[]) {
  using namespace desktop;
  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  auto registry = base::connectRegistry();
  if (!registry.valid()) {
    return 1;
  }
  audio::Audio service(executor, std::move(registry));
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), service);
  server.start();
  executor.run();
  return 1;
}
