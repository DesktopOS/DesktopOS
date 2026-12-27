/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application PCM playback and mixing
 **********************************************************/
#include "choice.h"
#include "interruptions.h"
#include "keeping.h"
#include "levels.h"
#include "mixer.h"
#include "pacing.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cassert>
#include <cmath>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <map>
#include <memory>
#include <optional>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <utility>
#include <window.capnp.h>
#include <window.rpc.h>

namespace desktop::audio {
namespace {
constexpr uint32_t kFrames = 1024, kBuffers = 8, kStride = 4096, kStreams = 32;
constexpr size_t kPoolSize = size_t{kBuffers} * kStride;

// How long sound goes to nobody after headphones disconnect, for the players told to pause to.
constexpr auto kHush = std::chrono::milliseconds(500);

// Microseconds on the monotonic clock.
uint64_t now() {
  return static_cast<uint64_t>(base::MonotonicClock::now().time_since_epoch().count() / 1000);
}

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

Choice::Kind kindOf(::AudioOutput::OutputKind kind) {
  switch (kind) {
  case ::AudioOutput::OutputKind::DISPLAY:
    return Choice::Kind::kDisplay;
  case ::AudioOutput::OutputKind::BLUETOOTH:
    return Choice::Kind::kBluetooth;
  case ::AudioOutput::OutputKind::USB:
    return Choice::Kind::kUsb;
  case ::AudioOutput::OutputKind::USB_HEADPHONES:
    return Choice::Kind::kUsbHeadphones;
  default:
    return Choice::Kind::kBuiltIn;
  }
}

// An audio-output device the service follows: its connection, through which it both lists outputs
// and plays, and what it lists.
struct Device {
  struct Output {
    std::string identifier, name, identity;
    Choice::Kind kind = Choice::Kind::kBuiltIn;
    // Whether it takes the master volume itself, and keeps one of its own (Levels).
    bool volume = false;
    bool own = false;
  };
  std::string name;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::AudioOutput::Client> client;
  std::vector<Output> outputs;
  // Whether it has listed its outputs once, and whether its connection or its playback failed,
  // after which its outputs are not offered.
  bool listed = false, failed = false;
  // The volume an output of its own keeps, and whether changes to it are followed.
  double level = 100;
  bool following = false;
};

// An output the service offers: a device's, under a label no other offered output has.
struct Offered {
  std::shared_ptr<Device> device;
  std::string identifier, identity, label;
  Choice::Kind kind = Choice::Kind::kBuiltIn;
  bool own = false;
};

// The service, which also serves the bar's volume (library/bar/README.md): the speaker, its
// tooltip, and a slider with Mute below it and the outputs to choose from below that.
class Audio : public rpc::Provider::Service, public bar::Actions {
public:
  Audio(base::Executor &executor, base::Channel registry);
  base::rpc::Handled connect(ConnectContext context) override;
  // The bar's slider, Mute and outputs, which do as setMasterVolume, setMasterMuted and
  // chooseOutput do.
  void setLevel(double percent) override;
  void setToggle(std::string toggle, bool on) override;
  void choose(std::string identity) override;
  // Shows on the bar what the keys left, stepMasterVolume and toggleMasterMuted being theirs, or
  // what the controls of the headphones playing did.
  void announce() { volumeItem_.announce(); }
  void showVolume();
  base::Async<SystemCallError> prepare();
  base::Task pump();
  size_t streamCount() const;
  void setVolume(double percent);
  // The master volume is `levels_`' now.
  void volumeChanged();
  void setMuted(bool muted);
  // Sets and unmutes, saving what changed, as the RPC controls do.
  void adjustVolume(double percent);
  void keep(const char *key, settings::Value value);
  base::Task saveVolume();
  double volume = 100;
  bool muted = false;
  uint32_t volumeGeneration = 1;

  // What every device lists that can play, devices in the order Device Manager names them.
  std::vector<Offered> offered() const;
  // The output to play through, as choice_ says.
  std::optional<Offered> wanted() const;
  // Chooses the offered output `identity` names, saving the choice unless it is one that takes over
  // when it connects.
  // False if none is offered.
  bool chooseOutput(const std::string &identity);
  uint32_t outputsGeneration = 1;

  base::Executor &executor;
  base::AsyncMutex controls;
  Changed changed;
  // The session's rate, or 0 without one, and how much is mixed at a time and how far ahead.
  uint32_t rate = 0;
  Pacing pacing;
  // Has `pacing` follow what the streams configured now need.
  void rethinkPacing();
  // How long a period mixed now would take to be heard, in microseconds.
  uint32_t latency() const {
    return microseconds(std::max(latencyFrames_, deviceFrames_ + pacing.ahead()));
  }
  uint64_t queued = 0, consumed = 0;
  bool pumping = false;
  // What the output that plays is called, or nothing while no stream is configured.
  const std::string &playingLabel() const { return playingLabel_; }

  // The times the device played silence for want of a period, and those a stream gave input late.
  Interruptions late, ranOut;
  // `stream` gave input `without` microseconds after it had run out.
  void streamRanOut(const Stream &stream, uint64_t without);

private:
  void advance();
  // The outputs offered, or the one wanted, may have changed.
  void outputsChanged();
  void setPreferred(std::string identity);
  base::Task followDevices();
  base::Task followOutputs(std::shared_ptr<Device> device);
  // Follows the volume a device's output keeps as it is changed there, until it lists none.
  base::Task followLevel(std::shared_ptr<Device> device, uint32_t since);
  // The output wanted, or the volume it keeps, may have changed.
  void useLevel();
  // Whether the session plays through the output wanted.
  bool current() const;
  // Whether every device listed so far has listed its outputs, so the wanted output is known.
  bool settled() const;
  // Configures `target`'s device to play through it and maps its pool.
  base::Async<SystemCallError> openSession(const Offered &target);
  // Plays until no stream is configured, another output is wanted, or the device fails, which
  // sets `failed`.
  base::Async<SystemCallError> play(bool &failed);
  // Stops the session's device and awaits every period it was given.
  base::Async<bool> endSession();
  // Mixes `frames` and gives them to the device.
  base::Async<SystemCallError> enqueue(uint32_t frames);
  uint32_t microseconds(uint32_t count) const {
    return rate ? static_cast<uint32_t>(uint64_t{count} * 1'000'000 / rate) : 0;
  }
  // Mixes the next period into `pcm`, which the caller plays or not.
  void mix(std::span<uint8_t> pcm);
  // The device played `count` frames of silence before a period, which came too late.
  void playedLate(uint32_t count);
  // Tells callers which of their buffers the period of `frames` just mixed finished with.
  void finishMixed(uint32_t frames);
  // Whether the session plays through headphones that disconnected.
  bool leftBehind() const;
  // Pauses what plays, for headphones that disconnected, and plays to nobody while it does, so
  // nothing is heard through whatever plays next.
  base::Async<bool> hush();
  base::Task pausePlayers();
  // The master volume as the mix applies it: unity where the session's output takes the volume
  // itself, which a period mixed at zero still silences.
  uint32_t masterGain() const;
  // Gives the session's output the master volume where it takes it, one call at a time, until it
  // has the latest. An output that refuses it has the volume applied to the samples instead.
  base::Async<bool> giveVolume();
  base::Task followVolume();
  Levels levels_;
  // The master volume the session plays at: `volume`, until another output is wanted, which may
  // keep a volume of its own.
  double sessionVolume_ = 100;
  // Holds the machine awake while sound plays, as keeping_ says: takes a hold through `power.hold`,
  // swaps it for another when the reason changes, and closes it when nothing sounds. See
  // services/audio.md#keeping-the-machine-awake.
  void rethinkHold();
  base::Task holdWhilePlaying();
  base::Async<base::Event> takeHold(const std::string &reason);
  Keeping keeping_;
  std::vector<std::string> sounding_;
  base::Event hold_;
  std::string held_;
  bool holding_ = false;
  base::Waiters holdChanged_{executor};
  std::unique_ptr<base::rpc::Client> powerTransport_;
  std::unique_ptr<rpc::PowerHold::Client> power_;
  bool powerReached_ = false;
  struct Caller {
    std::unique_ptr<Stream> stream;
    std::unique_ptr<rpc::Audio::Server> server;
    // The program it plays for, as the Loader names it, and its Loader session.
    std::string application;
    uint64_t session = 0;
  };
  std::vector<std::unique_ptr<Caller>> callers_;
  // Ranks the program `caller` plays for as visible (processSetBand) at `now`, in microseconds on
  // the monotonic clock: a program playing from a window it does not show is still in use.
  void rankSounding(const Caller &caller, uint64_t now);
  // Takes the band back from each program none of whose streams has sounded for Keeping::kQuiet,
  // as the hold on the machine goes, or from every program if `all`.
  void unrankQuiet(uint64_t now, bool all);
  void setSoundBand(const base::Process &payer, ProcessBand band);
  // The programs rankSounding ranked, by session: a duplicate of the process their streams are
  // charged to, and when one of them last sounded.
  struct Sounded {
    base::Process payer;
    uint64_t last = 0;
  };
  std::map<uint64_t, Sounded> sounded_;
  bool bandRefused_ = false;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::vector<std::shared_ptr<Device>> devices_;
  // Whether Device Manager has answered the first watch, and coroutines waiting for the outputs to
  // be known.
  bool devicesKnown_ = false;
  base::Waiters settling_{executor};
  // Which output is wanted; system.audio.output is what it prefers.
  Choice choice_;
  // The session: the device and output it plays through, its pool, and the periods it was given.
  std::shared_ptr<Device> playing_;
  std::string playingOutput_, playingLabel_;
  // Whether what plays is paused should that output go.
  bool pausedWithout_ = false;
  // How many of the output's frames lie between what was mixed last and what is heard, and how many
  // of them the device adds to what is queued for it.
  uint32_t latencyFrames_ = 0, deviceFrames_ = 0;
  // Whether the session's output takes the master volume itself, the percentage it was last
  // given, and whether a call giving it one is under way.
  bool outputVolume_ = false;
  double givenVolume_ = NAN;
  bool givingVolume_ = false;
  base::Waiters volumeGiven_{executor};
  struct Submitted {
    rpc::AudioOutput::SubmitSend send;
    uint32_t frames;
  };
  std::deque<Submitted> pending_;
  // The frames of all of them.
  uint32_t pendingFrames_ = 0;
  // How many frames to mix now, or 0, after the last submission to end and what was mixed since.
  uint32_t nextPeriod(uint32_t played, uint32_t mixed) const {
    return pacing.next(pendingFrames_, pending_.empty() ? 0 : pending_.front().frames,
                       pending_.size(), played, mixed);
  }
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
  Stream(Audio &audio, base::Process payer)
      : audio(audio), payer(std::move(payer)), changed(audio.executor),
        volumeChanged(audio.executor), outputsChanged(audio.executor) {}
  struct Slot {
    uint64_t lease = 0;
    // How long its last frame takes to be heard from when it was mixed, in microseconds.
    uint32_t latency = 0;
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
      audio.rethinkPacing();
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
    stream.outputsChanged.notify();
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
    auto wanted = context.params().getLatency() == ::Audio::Latency::INTERACTIVE;
    if (rate < 8000 || rate > 192000 || (channels != 1 && channels != 2)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    try {
      auto pool = base::Pageset::create(kPoolSize, kPagesetRevocable);
      pool.alloc(0, kPoolSize);
      pool.chargeIfRunning(payer.handle());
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
      supply = {};
      configured = true;
      canceled = false;
      interactive = wanted;
      audio.rethinkPacing();
      lastMixed = 0;
      context.handles.pages = std::move(shared);
      context.results().setMaxFrames(kFrames);
      context.results().setQueueBuffers(kBuffers);
      context.results().setOutputRate(audio.rate);
      context.results().setOutputPeriodFrames(audio.pacing.period(interactive));
      context.results().setLatency(audio.latency());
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
    if (auto without = supply.given(now())) {
      audio.streamRanOut(*this, without);
    }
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
      context.results().setLatency(slot.latency);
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
    constexpr double kStep = 5, kSlack = 1e-6;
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
  base::rpc::Handled outputs(OutputsContext context) override {
    if (context.params().getSince() == audio.outputsGeneration) {
      if (outputsWaiting) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      outputsWaiting = true;
      while (!ended && context.params().getSince() == audio.outputsGeneration) {
        co_await outputsChanged;
      }
      outputsWaiting = false;
    }
    if (ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto offered = audio.offered();
    auto list = context.results().initOutputs(static_cast<unsigned>(offered.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setIdentity(offered[index].identity.c_str());
      list[index].setName(offered[index].label.c_str());
      list[index].setDisplay(offered[index].kind == Choice::Kind::kDisplay);
    }
    auto wanted = audio.wanted();
    context.results().setPlaying(wanted ? wanted->identity.c_str() : "");
    context.results().setGeneration(audio.outputsGeneration);
    context.reply();
  }
  base::rpc::Handled chooseOutput(ChooseOutputContext context) override {
    if (audio.chooseOutput(context.params().getIdentity().cStr())) {
      context.reply();
    } else {
      context.fail(SystemCallError::kNotFound);
    }
    co_return;
  }
  base::rpc::Handled state(StateContext context) override {
    auto results = context.results();
    if (audio.rate) {
      results.setOutput(audio.playingLabel().c_str());
      results.setSampleRate(audio.rate);
      results.setPeriodFrames(audio.pacing.period());
      results.setLatency(audio.latency());
    }
    results.setStreams(static_cast<uint32_t>(audio.streamCount()));
    results.setLate(audio.late.count());
    results.setSilence(audio.late.duration());
    results.setRanOut(audio.ranOut.count());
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
    supply.ended();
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
  // The process the stream's pool is charged to: the caller's, from Provider.connect, or none for
  // the Loader's own connections, whose pools this service pays for.
  base::Process payer;
  Changed changed, volumeChanged, outputsChanged;
  bool volumeWaiting = false, outputsWaiting = false;
  base::Pageset pages;
  base::Vmar mapping;
  const uint8_t *pcm = nullptr;
  std::unique_ptr<Source> source;
  Supply supply;
  std::array<Slot, kBuffers> slots{};
  uint64_t nextLease = 0, lastMixed = 0;
  unsigned submitting = 0;
  bool configured = false, ended = false, canceled = false, draining = false;
  // Whether it asked for the least latency.
  bool interactive = false;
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
    auto applyOutput = [this](const settings::Value *value) {
      setPreferred(value && value->isString() ? value->asString() : std::string());
    };
    apply(settings_->get("volume"));
    applyMuted(settings_->get("muted"));
    applyOutput(settings_->get("output"));
    settings_->subscribe("volume", [apply](std::string_view, const settings::Value *,
                                           const settings::Value *after) { apply(after); });
    settings_->subscribe("muted",
                         [applyMuted](std::string_view, const settings::Value *,
                                      const settings::Value *after) { applyMuted(after); });
    settings_->subscribe("output",
                         [applyOutput](std::string_view, const settings::Value *,
                                       const settings::Value *after) { applyOutput(after); });
    settingsWatcher_ = std::make_unique<settings::Watcher>(
        executor, *settings_, settings::Roots{}, "system.audio",
        [](const settings::Diagnostic &error) {
          base::logWarning("The audio settings were not applied: %s.", error.format().c_str());
        });
  }
  showVolume();
  executor.spawn(followDevices());
}
void Audio::setVolume(double percent) {
  levels_.share(percent);
  volumeChanged();
}
void Audio::volumeChanged() {
  if (volume == levels_.volume()) {
    return;
  }
  volume = levels_.volume();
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
    if (levels_.set(percent)) {
      keep("volume", settings::Value(percent));
    } else {
      wanted()->device->level = percent;
    }
    volumeChanged();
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
  if (!current()) {
    return;
  }
  sessionVolume_ = volume;
  if (outputVolume_ && !givingVolume_) {
    executor.spawn(followVolume());
  }
}
bool Audio::current() const {
  auto target = playing_ ? wanted() : std::nullopt;
  return target && (target->device == playing_) && (target->identifier == playingOutput_);
}
void Audio::useLevel() {
  auto target = wanted();
  levels_.use(target && target->own ? std::optional(target->device->level) : std::nullopt);
  volumeChanged();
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
  // A choice only where there is one to make.
  auto outputs = offered();
  if (outputs.size() > 1) {
    state.level.choicesName = "Output";
    for (const auto &output : outputs) {
      state.level.choices.push_back({output.identity, output.label});
    }
    state.level.chosen = wanted()->identity;
  }
  state.notice = {muted ? 0.0f : static_cast<float>(volume / 100), muted ? "Muted" : percent};
  volumeItem_.publish(std::move(state));
}
void Audio::setLevel(double percent) { adjustVolume(percent); }
void Audio::choose(std::string identity) { (void)chooseOutput(identity); }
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
  caller->application = context.params().getApplication().cStr();
  caller->session = context.params().getSession();
  caller->stream = std::make_unique<Stream>(*this, context.paramHandles.payer.take());
  caller->server =
      std::make_unique<rpc::Audio::Server>(executor, std::move(client), *caller->stream);
  caller->server->onEnded(Stream::disconnected, caller->stream.get());
  caller->server->start();
  callers_.push_back(std::move(caller));
  context.reply();
}
void Audio::setPreferred(std::string identity) {
  if (choice_.prefer(std::move(identity))) {
    outputsChanged();
  }
}
void Audio::outputsChanged() {
  useLevel();
  // Keep zero reserved for an immediate read, including after generation wraparound.
  if (!++outputsGeneration) {
    ++outputsGeneration;
  }
  for (auto &caller : callers_) {
    caller->stream->outputsChanged.notify();
  }
  settling_.notify();
  showVolume();
}
std::vector<Offered> Audio::offered() const {
  std::vector<Offered> outputs;
  for (const auto &device : devices_) {
    if (device->failed) {
      continue;
    }
    for (const auto &output : device->outputs) {
      outputs.push_back(
          {device, output.identifier, output.identity, output.name, output.kind, output.own});
    }
  }
  // Outputs of the same name, as two identical monitors, are numbered after the first.
  std::vector<std::string> names;
  for (const auto &output : outputs) {
    names.push_back(output.label);
  }
  for (size_t index = 0; index < outputs.size(); ++index) {
    auto same =
        std::count(names.begin(), names.begin() + static_cast<ptrdiff_t>(index), names[index]);
    if (same) {
      outputs[index].label += " (" + std::to_string(same + 1) + ")";
    }
  }
  return outputs;
}
std::optional<Offered> Audio::wanted() const {
  auto outputs = offered();
  std::vector<Choice::Output> choices;
  for (const auto &output : outputs) {
    choices.push_back({output.identity, output.kind});
  }
  auto picked = choice_.among(choices);
  return picked ? std::optional(outputs[*picked]) : std::nullopt;
}
bool Audio::chooseOutput(const std::string &identity) {
  auto outputs = offered();
  auto found = std::ranges::find(outputs, identity, &Offered::identity);
  if (found == outputs.end()) {
    return false;
  }
  auto playing = wanted()->identity;
  auto saved = choice_.preferred();
  if (choice_.choose({found->identity, found->kind}) && (identity != saved)) {
    keep("output", settings::Value(identity));
  }
  if (wanted()->identity != playing) {
    outputsChanged();
  }
  return true;
}
bool Audio::settled() const {
  return devicesKnown_ && std::all_of(devices_.begin(), devices_.end(),
                                      [](const auto &device) { return device->listed; });
}
// Follows the audio-output class: each device that appears is opened once, and its outputs followed
// over that connection until it closes.
base::Task Audio::followDevices() {
  auto request = registry_.openRequest();
  request.setName("devices");
  auto opened = co_await request.send();
  if (!opened.ok()) {
    base::logError("The device registry could not be reached (%ld); there will be no output.",
                   static_cast<long>(opened.status()));
    devicesKnown_ = true;
    settling_.notify();
    co_return;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();
  uint64_t generation = 0;
  for (;;) {
    auto watch = registry.watchRequest();
    watch.setClass("audio-output");
    watch.setGeneration(generation);
    auto watched = co_await watch.send();
    if (!watched.ok()) {
      base::logError("Watching audio outputs failed (%ld).", static_cast<long>(watched.status()));
      devicesKnown_ = true;
      settling_.notify();
      co_return;
    }
    generation = watched.results().getGeneration();
    for (auto name : watched.results().getDevices()) {
      auto known = std::any_of(devices_.begin(), devices_.end(),
                               [&](const auto &device) { return device->name == name.cStr(); });
      if (known) {
        continue;
      }
      auto device = std::make_shared<Device>();
      device->name = name.cStr();
      auto open = registry.openRequest();
      open.setName(name);
      auto reached = co_await open.send();
      if (!reached.ok()) {
        base::logWarning("%s could not be opened (%ld).", name.cStr(),
                         static_cast<long>(reached.status()));
        device->listed = device->failed = true;
      } else {
        device->transport = std::make_unique<base::rpc::Client>(
            executor, reached.handles.device.take(), rpc::AudioOutput::kInterfaceId);
        device->client = std::make_unique<rpc::AudioOutput::Client>(*device->transport);
        device->transport->start();
        executor.spawn(followOutputs(device));
      }
      // In Device Manager's order, which is the order the volume's popup lists outputs in.
      auto after = std::find_if(devices_.begin(), devices_.end(),
                                [&](const auto &each) { return each->name > device->name; });
      devices_.insert(after, std::move(device));
    }
    devicesKnown_ = true;
    outputsChanged();
  }
}
base::Task Audio::followOutputs(std::shared_ptr<Device> device) {
  uint32_t since = 0;
  for (;;) {
    auto request = device->client->outputsRequest();
    request.setSince(since);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      break;
    }
    since = answered.results().getGeneration();
    // Headphones' own volume is known before they can be played through, so what plays is as loud
    // as they were left.
    auto own = false;
    for (auto output : answered.results().getOutputs()) {
      if ((output.getKind() == ::AudioOutput::OutputKind::BLUETOOTH) && output.getVolume()) {
        auto level = co_await device->client->volumeRequest().send();
        own = level.ok();
        if (own) {
          device->level = percentOf(level.results().getDecibels());
          if (!std::exchange(device->following, true)) {
            executor.spawn(followLevel(device, level.results().getGeneration()));
          }
        }
      }
    }
    auto before = std::exchange(device->outputs, {});
    for (auto output : answered.results().getOutputs()) {
      auto kind = kindOf(output.getKind());
      device->outputs.push_back({output.getIdentifier().cStr(), output.getName().cStr(),
                                 output.getIdentity().cStr(), kind,
                                 output.getVolume() && ((kind != Choice::Kind::kBluetooth) || own),
                                 (kind == Choice::Kind::kBluetooth) && own});
      const auto &listed = device->outputs.back();
      if (Choice::takesOver(kind) &&
          (std::ranges::find(before, listed.identity, &Device::Output::identity) == before.end())) {
        choice_.appeared(listed.identity);
      }
    }
    device->listed = true;
    outputsChanged();
  }
  base::logInfo("%s went away.", device->name.c_str());
  device->listed = device->failed = true;
  device->outputs.clear();
  std::erase(devices_, device);
  outputsChanged();
  // A session still on it ends when its playback fails; the connection goes with the last holder.
  if (device != playing_) {
    device->transport->stop();
  }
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
  // The service starts on demand, perhaps for this very stream, before devices have answered.
  while (!settled()) {
    co_await settling_;
  }
  if (pumping) {
    co_return SystemCallError::kSuccess;
  }
  auto target = wanted();
  if (!target) {
    co_return SystemCallError::kNotFound;
  }
  co_return co_await openSession(*target);
}
base::Async<SystemCallError> Audio::openSession(const Offered &target) {
  auto device = target.device;
  auto &output = *device->client;
  auto info = co_await output.infoRequest().send();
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
  Pacing::Device takes{selected, info.results().getPeriodFrames(),
                       std::min(kFrames, info.results().getBufferFrames()),
                       info.results().getBuffers(), 0};
  // The queue is never let run down to one submission.
  if (selected < 8000 || selected > 192000 || !takes.periodFrames ||
      takes.bufferFrames < takes.periodFrames || takes.buffers < 2) {
    co_return SystemCallError::kInvalid;
  }
  auto configure = output.configureRequest();
  configure.setSampleRate(selected);
  configure.setOutput(target.identifier.c_str());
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
    co_await output.stopRequest().send();
    outputMapping_ = {};
    outputPages_ = {};
    pcm_ = nullptr;
    co_return status;
  }
  // Streams already playing go on at the new rate.
  if (rate && selected != rate) {
    for (auto &caller : callers_) {
      if (caller->stream->configured) {
        caller->stream->source->retarget(selected);
      }
    }
  }
  rate = selected;
  takes.reserveFrames = configured.results().getReserveFrames();
  pacing.begin(takes);
  rethinkPacing();
  deviceFrames_ = latencyFrames_ = configured.results().getLatencyFrames();
  playing_ = device;
  playingOutput_ = target.identifier;
  playingLabel_ = target.label;
  sessionVolume_ = volume;
  pausedWithout_ = Choice::takesOver(target.kind);
  base::logInfo("Playing through %s (%s on %s) at %u Hz.", target.label.c_str(),
                target.identifier.c_str(), device->name.c_str(), selected);
  // An output that takes the volume itself has it before it starts, after any call to the last
  // session's output has returned.
  auto listed = std::find_if(device->outputs.begin(), device->outputs.end(), [&](const auto &each) {
    return each.identifier == target.identifier;
  });
  outputVolume_ = listed != device->outputs.end() && listed->volume;
  givenVolume_ = NAN;
  while (givingVolume_) {
    co_await volumeGiven_;
  }
  co_await giveVolume();
  co_return SystemCallError::kSuccess;
}
uint32_t Audio::masterGain() const {
  if (muted || !(sessionVolume_ > 0)) {
    return 0;
  }
  return outputVolume_ ? 65536 : gainOf(sessionVolume_);
}
base::Async<bool> Audio::giveVolume() {
  if (givingVolume_) {
    co_return true;
  }
  givingVolume_ = true;
  // Zero mixes silence, so the output keeps the volume it had.
  while (playing_ && outputVolume_ && sessionVolume_ > 0 && sessionVolume_ != givenVolume_) {
    auto device = playing_;
    auto percent = sessionVolume_;
    auto request = device->client->setVolumeRequest();
    request.setDecibels(static_cast<float>(decibelsOf(percent)));
    auto given = co_await request.send();
    if (device != playing_) {
      continue;
    }
    if (!given.ok()) {
      base::logWarning("%s did not take the volume (%ld); it is applied to the samples instead.",
                       device->name.c_str(), static_cast<long>(given.status()));
      outputVolume_ = false;
      break;
    }
    givenVolume_ = percent;
  }
  givingVolume_ = false;
  volumeGiven_.notify();
  co_return true;
}
base::Task Audio::followVolume() { co_await giveVolume(); }
base::Task Audio::followLevel(std::shared_ptr<Device> device, uint32_t since) {
  for (;;) {
    auto request = device->client->volumeRequest();
    request.setSince(since);
    auto told = co_await request.send();
    if (!told.ok()) {
      break;
    }
    since = told.results().getGeneration();
    device->level = percentOf(told.results().getDecibels());
    auto target = wanted();
    auto used = target && target->own && (target->device == device);
    // The output has it already.
    if (used && current()) {
      givenVolume_ = sessionVolume_ = device->level;
    }
    useLevel();
    // It was changed on the device, as a key changes it here.
    if (used) {
      announce();
    }
  }
  device->following = false;
}
base::Async<SystemCallError> Audio::enqueue(uint32_t frames) {
  auto &output = *playing_->client;
  auto acquired = co_await output.acquireRequest().send();
  if (!acquired.ok()) {
    co_return acquired.status();
  }
  auto lease = acquired.results();
  auto offset = lease.getOffset();
  if (lease.getCapacityFrames() < frames || offset > outputSize_ ||
      uint64_t{frames} * 4 > outputSize_ - offset) {
    co_return SystemCallError::kInvalid;
  }
  {
    base::TraceScope span(TraceCategory::kAudio, "mix");
    mix({pcm_ + offset, size_t{frames} * 4});
  }
  std::atomic_thread_fence(std::memory_order_release);
  auto submit = output.submitRequest();
  submit.setBuffer(lease.getBuffer());
  submit.setLease(lease.getLease());
  submit.setFrames(frames);
  pending_.push_back({submit.send(), frames});
  pendingFrames_ += frames;
  latencyFrames_ += frames;
  finishMixed(frames);
  co_return SystemCallError::kSuccess;
}
void Audio::mix(std::span<uint8_t> pcm) {
  auto now = audio::now();
  auto frames = pcm.size() / 4;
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
    stream.supply.mixed(stream.source->available() >= frames, now);
    sources[count++] = stream.source.get();
  }
  auto audible = render(std::span(sources).first(count), pcm, masterGain());
  // Who sounded, for the hold on the machine and the programs' bands; a silent period, as a muted
  // one is, names nobody.
  sounding_.clear();
  if (audible) {
    for (auto &caller : callers_) {
      if (caller->stream->configured && caller->stream->source->sounded()) {
        sounding_.push_back(caller->application);
        rankSounding(*caller, now);
      }
    }
  }
  unrankQuiet(now, false);
  if (keeping_.period(sounding_, now)) {
    rethinkHold();
  }
  ++queued;
}
void Audio::rethinkPacing() {
  pacing.want(std::ranges::any_of(callers_, [](const auto &caller) {
    return caller->stream->configured && caller->stream->interactive;
  }));
}
void Audio::playedLate(uint32_t count) {
  base::traceInstant(TraceCategory::kAudio, "period late");
  pacing.late();
  auto duration = microseconds(count);
  if (auto times = late.add(duration, now())) {
    base::logWarning("%s played %.1f ms of silence: a period came late (%llu since last logged).",
                     playingLabel_.c_str(), duration / 1000.0,
                     static_cast<unsigned long long>(times));
  }
}
void Audio::streamRanOut(const Stream &stream, uint64_t without) {
  base::traceInstant(TraceCategory::kAudio, "stream ran out");
  auto times = ranOut.add(without, now());
  if (!times) {
    return;
  }
  auto caller = std::ranges::find_if(
      callers_, [&](const auto &each) { return each->stream.get() == &stream; });
  base::logWarning("%s gave its sound %.1f ms late (%llu since last logged).",
                   caller == callers_.end() ? "A program" : (*caller)->application.c_str(),
                   static_cast<double>(without) / 1000.0, static_cast<unsigned long long>(times));
}
void Audio::finishMixed(uint32_t frames) {
  for (auto &caller : callers_) {
    auto &stream = *caller->stream;
    if (!stream.configured) {
      continue;
    }
    for (auto [buffer, frame] : stream.source->completed) {
      stream.slots[buffer].mixed = true;
      stream.slots[buffer].latency = microseconds(latencyFrames_ - (frames - frame));
    }
    stream.source->completed.clear();
    stream.changed.notify();
  }
}
bool Audio::leftBehind() const {
  auto outputs = offered();
  return pausedWithout_ && std::ranges::none_of(outputs, [this](const Offered &output) {
           return (output.device == playing_) && (output.identifier == playingOutput_);
         });
}
base::Async<bool> Audio::hush() {
  executor.spawn(pausePlayers());
  auto frames = pacing.period();
  latencyFrames_ = frames;
  std::vector<uint8_t> nowhere(size_t{frames} * 4);
  auto period = std::chrono::nanoseconds(uint64_t{frames} * 1'000'000'000 / rate);
  auto timer = base::Timer::create();
  auto start = base::MonotonicClock::now();
  for (auto at = start; (at < start + kHush) && streamCount(); at += period) {
    mix(nowhere);
    ++consumed;
    finishMixed(frames);
    timer.set(at + period);
    if (co_await base::Awaitable(executor, timer.handle()) != SystemCallError::kSuccess) {
      co_return false;
    }
  }
  co_return true;
}
base::Task Audio::pausePlayers() {
  auto request = registry_.openRequest();
  request.setName("windows");
  auto opened = co_await request.send();
  auto status = opened.status();
  if (opened.ok()) {
    base::rpc::Client transport(executor, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(transport);
    transport.start();
    status = (co_await compositor.pausePlaybackRequest().send()).status();
    transport.stop();
  }
  if (status != SystemCallError::kSuccess) {
    base::logWarning("Players could not be paused as the headphones disconnected: %ld.",
                     static_cast<long>(status));
  }
}
base::Async<SystemCallError> Audio::play(bool &failed) {
  auto moved = [this] {
    if (leftBehind()) {
      return true;
    }
    auto target = wanted();
    return target && (target->device != playing_ || target->identifier != playingOutput_);
  };
  SystemCallError status = SystemCallError::kSuccess;
  try {
    while (auto frames = streamCount() ? nextPeriod(0, 0) : 0) {
      status = co_await enqueue(frames);
      if (status != SystemCallError::kSuccess) {
        failed = true;
        co_return status;
      }
    }
    if (!pending_.empty()) {
      status = (co_await playing_->client->startRequest().send()).status();
      if (status != SystemCallError::kSuccess) {
        failed = true;
        co_return status;
      }
    }
    while (streamCount() && !moved()) {
      auto reply = co_await pending_.front().send;
      auto played = pending_.front().frames;
      pendingFrames_ -= played;
      pending_.pop_front();
      ++consumed;
      for (auto &caller : callers_) {
        caller->stream->changed.notify();
      }
      if (!reply.ok()) {
        failed = true;
        co_return reply.status();
      }
      // A device may count only what it has taken, so what is queued for it is the least it can be.
      latencyFrames_ = std::max(reply.results().getLatencyFrames(), pendingFrames_);
      base::traceCounter(TraceCategory::kAudio, "latency (us)", microseconds(latencyFrames_));
      if (auto silence = reply.results().getLateFrames()) {
        playedLate(silence);
      }
      uint32_t mixed = 0;
      while (auto frames = streamCount() && !moved() ? nextPeriod(played, mixed) : 0) {
        mixed += frames;
        status = co_await enqueue(frames);
        if (status != SystemCallError::kSuccess) {
          failed = true;
          co_return status;
        }
      }
    }
  } catch (const std::exception &thrown) {
    failed = true;
    co_return base::errorOf(thrown);
  }
  co_return SystemCallError::kSuccess;
}
base::Async<bool> Audio::endSession() {
  co_await playing_->client->stopRequest().send();
  // Canceled periods have left the device's queue as surely as played ones, and a drain waiting
  // for its last period must not wait for one that will never play.
  while (!pending_.empty()) {
    co_await pending_.front().send;
    pending_.pop_front();
    ++consumed;
  }
  pendingFrames_ = 0;
  for (auto &caller : callers_) {
    caller->stream->changed.notify();
  }
  outputMapping_ = {};
  outputPages_ = {};
  pcm_ = nullptr;
  latencyFrames_ = deviceFrames_ = 0;
  auto device = std::exchange(playing_, nullptr);
  playingOutput_.clear();
  playingLabel_.clear();
  // A device that went away while playing lets its connection go once the session has.
  if (device->failed) {
    device->transport->stop();
  }
  co_return true;
}
base::Task Audio::pump() {
  SystemCallError status = SystemCallError::kSuccess;
  for (;;) {
    bool failed = false;
    status = co_await play(failed);
    if (failed) {
      base::logWarning("Playing through %s failed: %ld.", playing_->name.c_str(),
                       static_cast<long>(status));
      playing_->failed = true;
      outputsChanged();
    }
    auto disconnected = leftBehind();
    co_await endSession();
    if (disconnected && streamCount()) {
      co_await hush();
    }
    if (!streamCount()) {
      status = SystemCallError::kSuccess;
      break;
    }
    // Another output is wanted, or this one failed: streams go on through the one now wanted.
    auto target = wanted();
    status = target ? co_await openSession(*target) : SystemCallError::kNotFound;
    if (status != SystemCallError::kSuccess) {
      break;
    }
  }
  if (status != SystemCallError::kSuccess) {
    base::logWarning("Audio output failed: %ld.", static_cast<long>(status));
    for (auto &caller : callers_) {
      caller->stream->cancel();
    }
  }
  rate = 0;
  pumping = false;
  unrankQuiet(0, true);
  if (keeping_.stopped()) {
    rethinkHold();
  }
  changed.notify();
}

void Audio::rankSounding(const Caller &caller, uint64_t now) {
  auto found = sounded_.find(caller.session);
  if (found == sounded_.end()) {
    // Kept even when the process cannot be duplicated, so that is not tried every period.
    Sounded sounded;
    if (caller.stream->payer.valid()) {
      try {
        sounded.payer = caller.stream->payer.duplicate();
      } catch (const std::exception &thrown) {
        base::logWarning("%s cannot be ranked as in use: %s.", caller.application.c_str(),
                         thrown.what());
      }
    }
    setSoundBand(sounded.payer, ProcessBand::kVisible);
    found = sounded_.emplace(caller.session, std::move(sounded)).first;
  }
  found->second.last = now;
}
void Audio::unrankQuiet(uint64_t now, bool all) {
  std::erase_if(sounded_, [this, now, all](auto &entry) {
    if (!all && (now - entry.second.last < Keeping::kQuiet)) {
      return false;
    }
    setSoundBand(entry.second.payer, ProcessBand::kNone);
    return true;
  });
}
void Audio::setSoundBand(const base::Process &payer, ProcessBand band) {
  if (!payer.valid()) {
    return;
  }
  auto error =
      base::processSetBand(payer.handle(), ProcessBandSource::kSound, band, base::systemHandle());
  if ((error != SystemCallError::kSuccess) && (error != SystemCallError::kPeerClosed) &&
      !std::exchange(bandRefused_, true)) {
    base::logWarning("Programs playing sound could not be ranked for memory: %ld.",
                     static_cast<long>(error));
  }
}
void Audio::rethinkHold() {
  if (keeping_.reason() == held_) {
    return;
  }
  if (!holding_) {
    holding_ = true;
    executor.spawn(holdWhilePlaying());
  }
  holdChanged_.notify();
}

base::Task Audio::holdWhilePlaying() {
  for (;;) {
    auto wanted = keeping_.reason();
    if (wanted == held_) {
      co_await holdChanged_;
      continue;
    }
    // A new hold before the old one goes, so the machine is never left unheld between them.
    auto taken = wanted.empty() ? base::Event() : co_await takeHold(wanted);
    hold_ = std::move(taken);
    // Recorded even when the hold was refused, so a refusal is not asked again every period; the
    // next change of reason tries again.
    held_ = std::move(wanted);
  }
}

base::Async<base::Event> Audio::takeHold(const std::string &reason) {
  if (!powerReached_) {
    powerReached_ = true;
    auto request = registry_.openRequest();
    request.setName("power.hold");
    auto opened = co_await request.send();
    if (!opened.ok()) {
      base::logWarning("Could not reach power.hold (%ld); playing sound will not keep the machine "
                       "awake.",
                       static_cast<long>(opened.status()));
      co_return base::Event();
    }
    powerTransport_ = std::make_unique<base::rpc::Client>(executor, opened.handles.service.take(),
                                                          rpc::PowerHold::kInterfaceId);
    power_ = std::make_unique<rpc::PowerHold::Client>(*powerTransport_);
    powerTransport_->start();
  }
  if (!power_) {
    co_return base::Event();
  }
  // The Power service restarts if it ends, and is opened again here.
  if (base::connectionLost(*powerTransport_)) {
    powerReached_ = false;
    co_return co_await takeHold(reason);
  }
  auto request = power_->holdRequest();
  request.setKind(::HoldKind::MACHINE);
  request.setReason(reason);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    base::logWarning("Holding the machine awake for sound failed with %ld.",
                     static_cast<long>(answered.status()));
    co_return base::Event();
  }
  co_return answered.handles.hold.take();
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
