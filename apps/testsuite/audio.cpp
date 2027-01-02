/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/process.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <limits>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <settings/registry.h>
#include <string_view>
#include <vector>

namespace desktop::audio_test {
// Exercise the physical playback contract before the mixer takes ownership. This runs against
// either native HDA or virtio, and skips only when the machine has no audio-output device.
base::Async<bool> exerciseOutput(base::Executor &executor, int &failures) {
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      printf("Audio output: %s\n", message);
      ++failures;
    }
  };
  auto registryOpened = co_await base::openService(executor, "devices");
  if (!registryOpened.ok()) {
    check(false, "device registry did not open");
    co_return false;
  }
  base::Channel registryChannel = registryOpened.handles.service.take();
  base::rpc::Client registryTransport(executor, std::move(registryChannel),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(registryTransport);
  registryTransport.start();
  auto list = devices.listRequest();
  list.setClass("audio-output");
  auto listed = co_await list.send();
  if (!listed.ok()) {
    check(false, "output listing failed");
    co_return false;
  }
  if (!listed.results().getDevices().size()) {
    bool required = base::commandLineOption("audiotest").has_value();
    check(!required, "audio controller was requested but no output driver bound");
    co_return !required;
  }
  auto open = devices.openRequest();
  open.setName(listed.results().getDevices()[0]);
  auto opened = co_await open.send();
  if (!opened.ok()) {
    check(false, "output did not open");
    co_return false;
  }
  base::Channel channel = opened.handles.device.take();
  base::rpc::Client transport(executor, std::move(channel), rpc::AudioOutput::kInterfaceId);
  rpc::AudioOutput::Client output(transport);
  transport.start();
  auto described = co_await output.infoRequest().send();
  if (!described.ok()) {
    check(false, "output info failed");
    co_return false;
  }
  auto period = described.results().getPeriodFrames();
  auto frames = described.results().getBufferFrames();
  auto depth = described.results().getBuffers();
  auto rates = described.results().getSampleRates();
  if (!period || frames > 16384 || frames < 4 * period || frames % period || depth < 2 ||
      depth > 32 || !rates.size()) {
    check(false, "invalid output capabilities");
    co_return false;
  }
  auto listedOutputs = co_await output.outputsRequest().send();
  check(listedOutputs.ok() && listedOutputs.results().getOutputs().size() &&
            listedOutputs.results().getGeneration(),
        "the device listed no output");
  if (listedOutputs.ok()) {
    for (auto each : listedOutputs.results().getOutputs()) {
      check(each.getIdentifier().size() && each.getName().size() && each.getIdentity().size(),
            "an output has no identifier, name or identity");
    }
  }
  auto configure = [&] {
    auto request = output.configureRequest();
    request.setSampleRate(rates[0]);
    return request.send();
  };
  auto elsewhere = output.configureRequest();
  elsewhere.setSampleRate(rates[0]);
  elsewhere.setOutput("no such output");
  check((co_await elsewhere.send()).status() == SystemCallError::kNotFound,
        "an output the device does not list was configured");
  auto configured = co_await configure();
  if (!configured.ok()) {
    check(false, "output configuration failed");
    co_return false;
  }
  base::Pageset pages = configured.handles.pages.take();
  auto size = pages.size();
  if (!size || size > 1024 * 1024) {
    check(false, "invalid output pool size");
    co_return false;
  }
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
  auto *pcm = reinterpret_cast<uint8_t *>(mapping.map(pages, size, MemoryPermissions::kReadWrite));
  memset(pcm, 0, size);
  check(base::pagesetRevoke(pages.handle()) == SystemCallError::kAccessDenied,
        "output client received revocation authority");
  check((co_await configure()).status() == SystemCallError::kNotReady,
        "second output configuration accepted");
  struct Lease {
    uint32_t buffer;
    uint64_t token;
  };
  std::vector<Lease> leases;
  for (uint32_t i = 0; i < depth; ++i) {
    auto acquired = co_await output.acquireRequest().send();
    if (!acquired.ok()) {
      check(false, "output acquisition failed");
      co_return false;
    }
    check(acquired.results().getCapacityFrames() == frames &&
              acquired.results().getOffset() <= size &&
              uint64_t(frames) * 4 <= size - acquired.results().getOffset(),
          "output lease is outside its pool");
    leases.push_back({acquired.results().getBuffer(), acquired.results().getLease()});
  }
  check((co_await output.acquireRequest().send()).status() == SystemCallError::kNotReady,
        "output pool exhaustion was not reported");
  auto bad = output.submitRequest();
  bad.setBuffer(leases[0].buffer);
  bad.setLease(leases[0].token);
  bad.setFrames(0);
  check((co_await bad.send()).status() == SystemCallError::kInvalid, "zero output frames accepted");
  auto stale = output.discardRequest();
  stale.setBuffer(leases[0].buffer);
  stale.setLease(leases[0].token);
  check((co_await stale.send()).status() == SystemCallError::kInvalid,
        "invalid-frame output submission did not consume its lease");
  auto replacement = co_await output.acquireRequest().send();
  if (!replacement.ok()) {
    check(false, "output lease did not become available after invalid submission");
    co_return false;
  }
  check(replacement.results().getLease() != leases[0].token, "output lease token repeated");
  leases[0] = {replacement.results().getBuffer(), replacement.results().getLease()};
  std::deque<rpc::AudioOutput::SubmitSend> pending;
  std::atomic_thread_fence(std::memory_order_release);
  for (auto lease : leases) {
    auto submit = output.submitRequest();
    submit.setBuffer(lease.buffer);
    submit.setLease(lease.token);
    submit.setFrames(frames);
    pending.push_back(submit.send());
  }
  check((co_await output.startRequest().send()).ok(), "output start failed");
  while (!pending.empty()) {
    check((co_await pending.front()).ok(), "output consumption failed");
    pending.pop_front();
  }
  check((co_await output.stopRequest().send()).ok(), "output stop failed");
  mapping = {};
  pages = {};
  // Stop a prebuffered session without START: every queued submission must be canceled.
  auto next = co_await configure();
  if (!next.ok()) {
    check(false, "output reconfiguration failed");
    co_return false;
  }
  base::Pageset nextPages = next.handles.pages.take();
  auto nextSize = nextPages.size();
  auto nextMapping = base::Vmar::reserve(kCurrentAddressSpace, nextSize);
  auto *nextPcm = reinterpret_cast<uint8_t *>(
      nextMapping.map(nextPages, nextSize, MemoryPermissions::kReadWrite));
  memset(nextPcm, 0, nextSize);
  for (uint32_t i = 0; i < depth; ++i) {
    auto acquired = co_await output.acquireRequest().send();
    if (!acquired.ok()) {
      check(false, "prebuffer cancellation acquisition failed");
      co_return false;
    }
    auto submit = output.submitRequest();
    submit.setBuffer(acquired.results().getBuffer());
    submit.setLease(acquired.results().getLease());
    submit.setFrames(frames);
    pending.push_back(submit.send());
  }
  check((co_await output.stopRequest().send()).ok(), "prebuffered output stop failed");
  while (!pending.empty()) {
    check((co_await pending.front()).status() == SystemCallError::kCanceled,
          "prebuffered output submission was not canceled");
    pending.pop_front();
  }
  nextMapping = {};
  nextPages = {};
  // Submissions of every length follow each other, short ones keep playback going, and old leases
  // cannot enter a new session.
  auto mixed = co_await configure();
  if (!mixed.ok()) {
    check(false, "output reconfiguration failed");
    co_return false;
  }
  auto reserve = mixed.results().getReserveFrames();
  base::Pageset mixedPages = mixed.handles.pages.take();
  auto old = output.discardRequest();
  old.setBuffer(leases[0].buffer);
  old.setLease(leases[0].token);
  check((co_await old.send()).status() == SystemCallError::kInvalid,
        "output accepted an old session lease");
  auto queue = [&](uint32_t length) -> base::Async<bool> {
    auto acquired = co_await output.acquireRequest().send();
    if (!acquired.ok()) {
      co_return false;
    }
    auto submit = output.submitRequest();
    submit.setBuffer(acquired.results().getBuffer());
    submit.setLease(acquired.results().getLease());
    submit.setFrames(length);
    pending.push_back(submit.send());
    co_return true;
  };
  if (period > 1) {
    check(co_await queue(period + 1), "output acquisition failed");
    check((co_await pending.front()).status() == SystemCallError::kInvalid,
          "part of a period was accepted");
    pending.pop_front();
  }
  // About 5 ms, and as many as keep past the reserve while one plays.
  auto brief = std::clamp((rates[0] / 190 + period - 1) / period * period, period, frames);
  auto count = 2 + (reserve + brief - 1) / brief;
  auto okay = co_await queue(period) && co_await queue(frames);
  for (uint32_t each = 0; each < count; ++each) {
    okay = okay && co_await queue(brief);
  }
  check(okay && (co_await output.startRequest().send()).ok(), "short output start failed");
  uint32_t late = 0;
  for (unsigned turn = 0; okay && !pending.empty(); ++turn) {
    auto played = co_await pending.front();
    pending.pop_front();
    okay = played.ok();
    late += okay && played.results().getLateFrames() ? 1 : 0;
    if (okay && (turn >= 1) && (turn < 200)) {
      okay = co_await queue(brief);
    }
  }
  check(okay, "short output submissions were not all played");
  base::logInfo("Audio output: %u of 200 submissions of %u frames, %u ahead, came late.", late,
                brief, count);
  check((co_await output.stopRequest().send()).ok(), "short output stop failed");
  transport.stop();
  registryTransport.stop();
  co_return true;
}

// With two devices attached (tools/run.py --audio-device virtio,virtio), both outputs are listed
// and told apart, the machine's own plays until another is chosen, choosing moves a playing stream
// to the other device without ending it, and the choice is saved and followed from the settings.
base::Async<bool> exerciseChoice(base::Executor &executor, int &failures) {
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      printf("Audio outputs: %s\n", message);
      ++failures;
    }
  };
  auto opened = co_await base::openService(executor, "audio");
  if (!opened.ok()) {
    check(false, "service did not open");
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();
  auto listed = co_await audio.outputsRequest().send();
  if (!listed.ok() || listed.results().getOutputs().size() < 2) {
    check(false, "two devices' outputs were not listed");
    co_return false;
  }
  auto outputs = listed.results().getOutputs();
  check(outputs[0].getIdentity() != outputs[1].getIdentity() &&
            outputs[0].getName() != outputs[1].getName(),
        "two outputs share an identity or a name");
  // The machine's own plays before a USB device's, whichever is listed first.
  auto playing = listed.results().getPlaying() == outputs[1].getIdentity() ? 1u : 0u;
  std::string first = outputs[playing].getIdentity().cStr();
  std::string second = outputs[1 - playing].getIdentity().cStr();
  check(listed.results().getPlaying() == first, "neither output is the one to play");
  auto choose = [&](const std::string &identity) {
    auto request = audio.chooseOutputRequest();
    request.setIdentity(identity.c_str());
    return request.send();
  };
  check((co_await choose("no such output")).status() == SystemCallError::kNotFound,
        "an output that is not listed was chosen");

  auto configure = audio.configureRequest();
  configure.setSampleRate(48000);
  configure.setChannels(2);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    check(false, "a stream was not configured");
    co_return false;
  }
  base::Pageset pages = configured.handles.pages.take();
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, pages.size());
  auto *pcm =
      reinterpret_cast<uint8_t *>(mapping.map(pages, pages.size(), MemoryPermissions::kReadWrite));
  auto frames = configured.results().getMaxFrames();
  // A quiet square wave, a few buffers at a time.
  auto play = [&](unsigned buffers) -> base::Async<bool> {
    std::vector<rpc::Audio::SubmitSend> sent;
    for (unsigned index = 0; index < buffers; ++index) {
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok()) {
        co_return false;
      }
      auto *samples = reinterpret_cast<int16_t *>(pcm + acquired.results().getOffset());
      for (uint32_t frame = 0; frame < frames; ++frame) {
        samples[frame * 2] = samples[frame * 2 + 1] = (frame / 50) % 2 ? 500 : -500;
      }
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(frames);
      sent.push_back(submit.send());
    }
    auto ok = true;
    for (auto &each : sent) {
      ok = (co_await each).ok() && ok;
    }
    co_return ok;
  };
  check(co_await play(4), "the stream did not play through the first output");
  auto watch = audio.outputsRequest();
  watch.setSince(listed.results().getGeneration());
  auto changed = watch.send();
  check((co_await choose(second)).ok(), "the second output was not chosen");
  auto moved = co_await changed;
  check(moved.ok() && moved.results().getPlaying() == second,
        "choosing an output did not make it the one playing");
  check(co_await play(8), "the stream did not go on playing through the second output");
  check((co_await audio.drainRequest().send()).ok(),
        "the stream did not drain on the second output");
  check((co_await audio.stopRequest().send()).ok(), "the stream did not stop");

  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.audio", error);
  auto timer = base::Timer::create();
  auto pause = [&](uint64_t delay) -> base::Async<bool> {
    timer.setAfter(std::chrono::microseconds(delay));
    co_return (co_await base::Awaitable(executor, timer.handle())) == SystemCallError::kSuccess;
  };
  if (store) {
    (void)co_await pause(1200000);
    const auto *saved = store->reload(error) ? store->get("output") : nullptr;
    check(saved && saved->isString() && saved->asString() == second,
          "the chosen output was not saved");
    // An empty choice is the machine's own output, as a fresh system has.
    check(store->set("output", settings::Value(std::string()), error) && store->save(error),
          "the output setting could not be cleared");
    (void)co_await pause(400000);
    auto followed = co_await audio.outputsRequest().send();
    check(followed.ok() && followed.results().getPlaying() == first,
          "audio did not follow the output setting");
  } else {
    check(false, "audio setting did not open");
  }
  transport.stop();
  co_return true;
}

// The service holds the machine awake while it plays anything but silence, naming the program
// playing, and lets go once nothing plays (services/audio.md#keeping-the-machine-awake).
base::Async<bool> exerciseHold(base::Executor &executor, int &failures) {
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      printf("Audio hold: %s\n", message);
      ++failures;
    }
  };
  auto statusOpened = co_await base::openService(executor, "power.status");
  auto opened = co_await base::openService(executor, "audio");
  if (!statusOpened.ok() || !opened.ok()) {
    check(false, "power.status or audio did not open");
    co_return false;
  }
  base::rpc::Client statusTransport(executor, statusOpened.handles.service.take(),
                                    rpc::PowerStatus::kInterfaceId);
  rpc::PowerStatus::Client status(statusTransport);
  statusTransport.start();
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();

  auto timer = base::Timer::create();
  auto pause = [&](uint64_t delay) -> base::Async<bool> {
    timer.setAfter(std::chrono::microseconds(delay));
    co_return (co_await base::Awaitable(executor, timer.handle())) == SystemCallError::kSuccess;
  };
  // Whether the service holds the machine for this program, waiting up to `wait` microseconds for
  // it to be as `wanted`.
  auto held = [&](bool wanted, uint64_t wait) -> base::Async<bool> {
    for (uint64_t waited = 0;; waited += 100'000) {
      auto answer = co_await status.holdersRequest().send();
      auto found = false;
      if (answer.ok()) {
        for (auto holder : answer.results().getHolders()) {
          found |= std::string_view(holder.getApplication().cStr()).ends_with("Audio") &&
                   std::string_view(holder.getReason().cStr()).find("TestSuite") !=
                       std::string_view::npos;
        }
      }
      if (found == wanted || waited >= wait) {
        co_return found;
      }
      (void)co_await pause(100'000);
    }
  };

  // Heard, whatever the volume image kept from earlier runs; put back after.
  auto before = co_await audio.masterVolumeRequest().send();
  auto setMuted = audio.setMasterMutedRequest();
  setMuted.setMuted(false);
  auto setVolume = audio.setMasterVolumeRequest();
  setVolume.setPercent(50);
  check(before.ok() && (co_await setMuted.send()).ok() && (co_await setVolume.send()).ok(),
        "the master volume could not be set");

  auto configure = audio.configureRequest();
  configure.setSampleRate(48000);
  configure.setChannels(2);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    check(false, "a stream was not configured");
    co_return false;
  }
  base::Pageset pages = configured.handles.pages.take();
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, pages.size());
  auto *pcm =
      reinterpret_cast<uint8_t *>(mapping.map(pages, pages.size(), MemoryPermissions::kReadWrite));
  auto frames = configured.results().getMaxFrames();
  auto play = [&](unsigned buffers, int16_t level) -> base::Async<bool> {
    std::vector<rpc::Audio::SubmitSend> sent;
    for (unsigned index = 0; index < buffers; ++index) {
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok()) {
        co_return false;
      }
      auto *samples = reinterpret_cast<int16_t *>(pcm + acquired.results().getOffset());
      for (uint32_t frame = 0; frame < frames; ++frame) {
        samples[frame * 2] = samples[frame * 2 + 1] =
            static_cast<int16_t>((frame / 50) % 2 ? level : -level);
      }
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(frames);
      sent.push_back(submit.send());
    }
    auto ok = true;
    for (auto &each : sent) {
      ok = (co_await each).ok() && ok;
    }
    co_return ok;
  };

  check(co_await play(4, 0) && !co_await held(false, 0), "silence held the machine awake");
  check(co_await play(8, 500) && co_await held(true, 5'000'000),
        "playing sound did not hold the machine awake");
  check((co_await audio.drainRequest().send()).ok() && (co_await audio.stopRequest().send()).ok(),
        "the stream did not drain and stop");
  // At once if no other stream is configured, and otherwise once five seconds pass in silence.
  check(!co_await held(false, 10'000'000), "the hold outlasted the sound");

  if (before.ok()) {
    auto putMuted = audio.setMasterMutedRequest();
    putMuted.setMuted(before.results().getMuted());
    auto putVolume = audio.setMasterVolumeRequest();
    putVolume.setPercent(before.results().getPercent());
    // Setting the volume unmutes, so the mute goes back last.
    check((co_await putVolume.send()).ok() && (co_await putMuted.send()).ok(),
          "the master volume could not be put back");
  }
  transport.stop();
  statusTransport.stop();
  co_return true;
}

// The service says what plays and counts the times a stream was late with its input
// (services/audio.md#interruptions).
base::Async<bool> exerciseInterruptions(base::Executor &executor, int &failures) {
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      printf("Audio interruptions: %s\n", message);
      ++failures;
    }
  };
  auto opened = co_await base::openService(executor, "audio");
  if (!opened.ok()) {
    check(false, "service did not open");
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();
  auto configure = audio.configureRequest();
  configure.setSampleRate(48000);
  configure.setChannels(2);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    check(false, "a stream was not configured");
    co_return false;
  }
  auto pages = configured.handles.pages.take();
  // One buffer, silent as the pool begins, answered once it is mixed.
  auto play = [&]() -> base::Async<bool> {
    auto acquired = co_await audio.acquireRequest().send();
    if (!acquired.ok()) {
      co_return false;
    }
    auto submit = audio.submitRequest();
    submit.setBuffer(acquired.results().getBuffer());
    submit.setLease(acquired.results().getLease());
    submit.setFrames(acquired.results().getCapacityFrames());
    co_return (co_await submit.send()).ok();
  };
  auto timer = base::Timer::create();
  auto pause = [&](std::chrono::milliseconds delay) -> base::Async<bool> {
    timer.setAfter(delay);
    co_return (co_await base::Awaitable(executor, timer.handle())) == SystemCallError::kSuccess;
  };
  check(co_await play(), "the stream did not play");
  auto before = co_await audio.stateRequest().send();
  check(before.ok() && before.results().getOutput().size() && before.results().getStreams() &&
            before.results().getSampleRate() && before.results().getPeriodFrames() &&
            before.results().getLatency(),
        "the service did not say what plays");
  (void)co_await pause(std::chrono::milliseconds(100));
  check(co_await play(), "the stream did not play again");
  auto after = co_await audio.stateRequest().send();
  check(before.ok() && after.ok() &&
            (after.results().getRanOut() == before.results().getRanOut() + 1),
        "a stream that gave input late was not counted once");
  check((co_await audio.drainRequest().send()).ok(), "the stream did not drain");
  check(co_await play(), "the stream did not play after draining");
  auto drained = co_await audio.stateRequest().send();
  check(after.ok() && drained.ok() &&
            (drained.results().getRanOut() == after.results().getRanOut()),
        "a stream that drained was counted as late");
  check((co_await audio.stopRequest().send()).ok(), "the stream did not stop");
  transport.stop();
  co_return true;
}

// An interactive stream has less mixed ahead than one that plays, whatever else plays, and only
// while it is there (services/audio.md#latency).
base::Async<bool> exerciseLatency(base::Executor &executor, int &failures) {
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      printf("Audio latency: %s\n", message);
      ++failures;
    }
  };
  struct Stream {
    Stream(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::Audio::kInterfaceId), audio(transport) {
      transport.start();
    }
    base::rpc::Client transport;
    rpc::Audio::Client audio;
    base::Pageset pages;
    uint32_t period = 0, latency = 0;
  };
  auto begin = [&](::Audio::Latency latency) -> base::Async<std::unique_ptr<Stream>> {
    auto opened = co_await base::openService(executor, "audio");
    if (!opened.ok()) {
      co_return nullptr;
    }
    auto stream = std::make_unique<Stream>(executor, opened.handles.service.take());
    auto configure = stream->audio.configureRequest();
    configure.setSampleRate(48000);
    configure.setChannels(2);
    configure.setLatency(latency);
    auto configured = co_await configure.send();
    if (!configured.ok()) {
      co_return nullptr;
    }
    stream->pages = configured.handles.pages.take();
    stream->period = configured.results().getOutputPeriodFrames();
    stream->latency = configured.results().getLatency();
    co_return stream;
  };
  // Waits for the periods mixed so far to be played, and answers how long one takes from then on.
  auto timer = base::Timer::create();
  auto settle = [&](Stream &stream) -> base::Async<uint32_t> {
    timer.setAfter(std::chrono::milliseconds(200));
    (void)co_await base::Awaitable(executor, timer.handle());
    auto state = co_await stream.audio.stateRequest().send();
    co_return state.ok() ? state.results().getLatency() : 0;
  };
  auto music = co_await begin(::Audio::Latency::PLAYBACK);
  if (!music) {
    check(false, "a stream was not configured");
    co_return false;
  }
  auto relaxed = co_await settle(*music);
  auto game = co_await begin(::Audio::Latency::INTERACTIVE);
  if (!game) {
    check(false, "an interactive stream was not configured");
    co_return false;
  }
  check(game->period < music->period, "an interactive stream is mixed as much at a time");
  auto prompt = co_await settle(*music);
  check(prompt && (prompt < relaxed), "an interactive stream did not shorten the queue");
  check((co_await game->audio.stopRequest().send()).ok(), "the interactive stream did not stop");
  auto again = co_await settle(*music);
  check(again > prompt, "the queue stayed short once the interactive stream was gone");
  base::logInfo("Audio latency: %u us for playback, %u us for an interactive stream, %u us after.",
                relaxed, prompt, again);
  check((co_await music->audio.stopRequest().send()).ok(), "the stream did not stop");
  game->transport.stop();
  music->transport.stop();
  co_return true;
}

base::Task exercise(base::Executor &executor, int &failures) {
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      printf("Audio: %s\n", message);
      ++failures;
    }
  };
  auto opened = co_await base::openService(executor, "audio");
  if (!opened.ok()) {
    check(false, "service did not open");
    executor.stop();
    co_return;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();
  auto tests = [&]() -> base::Async<bool> {
    if (!co_await exerciseOutput(executor, failures))
      co_return false;
    // Master controls are independent of stream configuration and device availability. The
    // volume image keeps the mute from earlier runs, so start unmuted and restore it at the end.
    auto setMuted = [&](bool muted) {
      auto request = audio.setMasterMutedRequest();
      request.setMuted(muted);
      return request.send();
    };
    auto previous = co_await audio.masterVolumeRequest().send();
    if (!previous.ok() || !(co_await setMuted(false)).ok()) {
      check(false, "master volume did not read");
      co_return false;
    }
    auto originalMuted = previous.results().getMuted();
    auto initial = co_await audio.masterVolumeRequest().send();
    if (!initial.ok()) {
      check(false, "master volume did not read");
      co_return false;
    }
    auto original = initial.results().getPercent();
    auto setMaster = [&](double percent) {
      auto request = audio.setMasterVolumeRequest();
      request.setPercent(percent);
      return request.send();
    };
    check((co_await setMaster(std::numeric_limits<double>::quiet_NaN())).status() ==
              SystemCallError::kInvalid,
          "NaN master volume accepted");
    check((co_await setMaster(std::numeric_limits<double>::infinity())).status() ==
              SystemCallError::kInvalid,
          "infinite master volume accepted");
    auto watchRequest = audio.masterVolumeRequest();
    watchRequest.setSince(initial.results().getGeneration());
    auto watch = watchRequest.send();
    auto duplicate = audio.masterVolumeRequest();
    duplicate.setSince(initial.results().getGeneration());
    check((co_await duplicate.send()).status() == SystemCallError::kNotReady,
          "duplicate master wait accepted");
    auto immediate = co_await audio.masterVolumeRequest().send();
    check(immediate.ok() && immediate.results().getPercent() == original,
          "immediate read refused alongside master wait");
    check((co_await setMaster(original)).ok(), "unchanged master set failed");
    auto unchanged = co_await audio.masterVolumeRequest().send();
    check(unchanged.ok() &&
              unchanged.results().getGeneration() == initial.results().getGeneration(),
          "unchanged master volume advanced its generation");
    check((co_await setMaster(original == 25 ? 30 : 25)).ok(), "master set failed");
    auto changed = co_await watch;
    check(changed.ok() && changed.results().getGeneration() != initial.results().getGeneration(),
          "master change did not wake the wait");

    // A control-only connection sees the same state and can close with a parked wait.
    auto controlOpened = co_await base::openService(executor, "audio");
    check(controlOpened.ok(), "control connection did not open");
    if (controlOpened.ok()) {
      base::Channel controlChannel = controlOpened.handles.service.take();
      base::rpc::Client controlTransport(executor, std::move(controlChannel),
                                         rpc::Audio::kInterfaceId);
      rpc::Audio::Client control(controlTransport);
      controlTransport.start();
      auto shared = co_await control.masterVolumeRequest().send();
      check(shared.ok() && shared.results().getPercent() == changed.results().getPercent(),
            "master volume differs between connections");
      if (shared.ok()) {
        auto request = control.masterVolumeRequest();
        request.setSince(shared.results().getGeneration());
        auto waiting = request.send();
        controlTransport.stop();
        check(!(co_await waiting).ok(), "closing control connection did not cancel its wait");
      }
    }

    settings::Diagnostic error;
    auto store = settings::domain::open({}, "system.audio", error);
    auto timer = base::Timer::create();
    auto pause = [&](uint64_t delay) -> base::Async<bool> {
      timer.setAfter(std::chrono::microseconds(delay));
      co_return (co_await base::Awaitable(executor, timer.handle())) == SystemCallError::kSuccess;
    };

    // Whether what was changed is saved, for which a busy machine may need longer than the delay.
    auto becomes = [&](std::function<bool()> changed) -> base::Async<bool> {
      for (auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);;) {
        if (store->reload(error) && changed()) {
          co_return true;
        }
        if (std::chrono::steady_clock::now() >= until) {
          co_return false;
        }
        (void)co_await pause(100000);
      }
    };
    if (store) {
      auto saved = store->get("volume")->asNumber();
      auto target = saved == 75 ? 70.0 : 75.0;
      (void)co_await pause(600000);
      auto set = std::chrono::steady_clock::now();
      check((co_await setMaster(target)).ok(), "second master set failed");
      (void)co_await pause(600000);
      auto early = store->reload(error) && store->get("volume")->asNumber() == saved;
      check(early || (std::chrono::steady_clock::now() - set >= std::chrono::seconds(1)),
            "master volume saved before its rearmed delay");
      check(co_await becomes([&] { return store->get("volume")->asNumber() == target; }),
            "master volume did not persist after the delay");
      check(store->set("volume", settings::Value(37.0), error) && store->save(error),
            "external volume setting failed");
      (void)co_await pause(400000);
      auto external = co_await audio.masterVolumeRequest().send();
      check(external.ok() && external.results().getPercent() == 37,
            "audio did not follow the volume setting");
    } else {
      check(false, "audio setting did not open");
    }
    check((co_await setMaster(-1)).ok(), "negative master volume did not clamp");
    auto lowest = co_await audio.masterVolumeRequest().send();
    check(lowest.ok() && lowest.results().getPercent() == 0,
          "negative master volume did not clamp to zero");
    check((co_await setMaster(101)).ok(), "high master volume did not clamp");
    auto full = co_await audio.masterVolumeRequest().send();
    check(full.ok() && full.results().getPercent() == 100, "master volume did not clamp to unity");

    auto stepMaster = [&](bool up) {
      auto request = audio.stepMasterVolumeRequest();
      request.setUp(up);
      return request.send();
    };
    struct Step {
      double from;
      bool up;
      double to;
    };
    for (auto step :
         {Step{50, true, 55}, Step{50, false, 45}, Step{37, true, 40}, Step{37, false, 35},
          Step{100, true, 100}, Step{0, false, 0}, Step{98, true, 100}, Step{2, false, 0},
          Step{29.9999999, false, 25}, Step{30.0000001, true, 35}}) {
      check((co_await setMaster(step.from)).ok(), "master step setup failed");
      auto before = co_await audio.masterVolumeRequest().send();
      check((co_await stepMaster(step.up)).ok(), "master step failed");
      auto after = co_await audio.masterVolumeRequest().send();
      check(after.ok() && after.results().getPercent() == step.to,
            "master step did not reach the bounded next multiple");
      if (before.ok() && after.ok()) {
        check((before.results().getGeneration() == after.results().getGeneration()) ==
                  (step.from == step.to),
              "master step generation did not follow a value change");
      }
    }
    check((co_await setMaster(37)).ok(), "rapid master step setup failed");
    auto beforeSteps = co_await audio.masterVolumeRequest().send();
    auto stepWatchRequest = audio.masterVolumeRequest();
    stepWatchRequest.setSince(beforeSteps.results().getGeneration());
    auto stepWatch = stepWatchRequest.send();
    // Issue repeats without reading or awaiting in between: each uses the service's current value.
    auto firstStep = stepMaster(true);
    auto secondStep = stepMaster(true);
    auto thirdStep = stepMaster(false);
    check((co_await firstStep).ok() && (co_await secondStep).ok() && (co_await thirdStep).ok(),
          "rapid master steps failed");
    auto stepped = co_await audio.masterVolumeRequest().send();
    check(stepped.ok() && stepped.results().getPercent() == 40,
          "rapid master steps lost changes or changed order");
    check((co_await stepWatch).ok(), "master step did not wake a volume follower");

    // Muting keeps the level, and changing the level unmutes.
    auto read = [&]() { return audio.masterVolumeRequest().send(); };
    auto toggle = [&]() { return audio.toggleMasterMutedRequest().send(); };
    auto audible = co_await read();
    auto muteWatchRequest = audio.masterVolumeRequest();
    muteWatchRequest.setSince(audible.results().getGeneration());
    auto muteWatch = muteWatchRequest.send();
    check((co_await setMuted(true)).ok(), "master mute failed");
    auto muted = co_await muteWatch;
    check(muted.ok() && muted.results().getMuted() && muted.results().getPercent() == 40 &&
              muted.results().getGeneration() != audible.results().getGeneration(),
          "master mute did not keep the level, advance the generation, and wake a follower");
    check((co_await setMuted(true)).ok(), "repeated master mute failed");
    auto again = co_await read();
    check(again.ok() && again.results().getGeneration() == muted.results().getGeneration(),
          "repeated master mute advanced its generation");
    check((co_await toggle()).ok(), "master mute toggle failed");
    auto toggled = co_await read();
    check(toggled.ok() && !toggled.results().getMuted() && toggled.results().getPercent() == 40,
          "master mute toggle did not unmute at the kept level");
    auto firstToggle = toggle();
    auto secondToggle = toggle();
    auto thirdToggle = toggle();
    check((co_await firstToggle).ok() && (co_await secondToggle).ok() &&
              (co_await thirdToggle).ok(),
          "rapid master mute toggles failed");
    auto rapid = co_await read();
    check(rapid.ok() && rapid.results().getMuted(), "rapid master mute toggles were lost");
    check((co_await stepMaster(true)).ok(), "muted master step failed");
    auto unmuted = co_await read();
    check(unmuted.ok() && !unmuted.results().getMuted() && unmuted.results().getPercent() == 45,
          "a master step did not unmute and step from the kept level");
    check((co_await setMaster(100)).ok() && (co_await setMuted(true)).ok(),
          "master limit mute setup failed");
    check((co_await stepMaster(true)).ok(), "muted master step at the limit failed");
    auto limit = co_await read();
    check(limit.ok() && !limit.results().getMuted() && limit.results().getPercent() == 100,
          "a master step at the limit did not unmute");
    check((co_await setMuted(true)).ok() && (co_await setMaster(100)).ok(),
          "muted master set failed");
    auto set = co_await read();
    check(set.ok() && !set.results().getMuted(), "setting the master volume did not unmute");
    if (store) {
      check((co_await setMuted(true)).ok(), "master mute before saving failed");
      check(co_await becomes([&] { return store->get("muted")->asBoolean(); }),
            "master mute did not persist after the delay");
      check(store->set("muted", settings::Value(false), error) && store->save(error),
            "external mute setting failed");
      (void)co_await pause(400000);
      auto external = co_await read();
      check(external.ok() && !external.results().getMuted(),
            "audio did not follow the mute setting");
    }

    check((co_await setMaster(original)).ok() && (co_await setMuted(originalMuted)).ok(),
          "original master volume did not restore");
    (void)co_await pause(1200000);

    auto configure = [&](uint32_t rate, uint32_t channels) {
      auto request = audio.configureRequest();
      request.setSampleRate(rate);
      request.setChannels(channels);
      return request.send();
    };
    check((co_await configure(0, 2)).status() == SystemCallError::kInvalid,
          "invalid rate accepted");
    check((co_await configure(48000, 3)).status() == SystemCallError::kInvalid,
          "invalid channels accepted");
    check((co_await audio.acquireRequest().send()).status() == SystemCallError::kNotReady,
          "unconfigured acquisition accepted");
    auto configured = co_await configure(8000, 1);
    if (configured.status() == SystemCallError::kNotFound) {
      puts("Audio playback skipped: no audio-output device attached.");
      co_return true;
    }
    if (!configured.ok()) {
      check(false, "configuration failed");
      co_return false;
    }
    auto frames = configured.results().getMaxFrames();
    auto count = configured.results().getQueueBuffers();
    check(configured.results().getOutputRate() >= 8000 &&
              configured.results().getOutputRate() <= 192000 &&
              configured.results().getOutputPeriodFrames() > 0 &&
              configured.results().getOutputPeriodFrames() <= 1024,
          "invalid output mixing quantum");
    base::Pageset pages = configured.handles.pages.take();
    auto size = pages.size();
    if (!size || size > uint64_t{1024} * 1024 || !frames || !count || count > 32) {
      check(false, "invalid pool metadata");
      co_return false;
    }
    // The pool is charged to this program, the connection's payer (Provider.connect), so the pages
    // it writes count here. One page of slack for another thread letting go of one meanwhile; a
    // pool charged to the service would add nothing.
    auto charged = [] {
      ProcessMemoryInfo info = {};
      return base::processMemoryInfo(kCurrentProcess, &info) == SystemCallError::kSuccess
                 ? info.pagesetPages + info.pagesetCompressedPages
                 : 0;
    };
    auto chargedBefore = charged();
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto *pcm =
        reinterpret_cast<uint8_t *>(mapping.map(pages, size, MemoryPermissions::kReadWrite));
    memset(pcm, 0, size);
    check(charged() + 1 >= chargedBefore + size / 0x1000,
          "the stream's pool was not charged to its client");
    check(base::pagesetRevoke(pages.handle()) == SystemCallError::kAccessDenied,
          "client received pool revocation authority");
    auto invalidLease = co_await audio.acquireRequest().send();
    if (!invalidLease.ok()) {
      check(false, "invalid-frame lease acquisition failed");
      co_return false;
    }
    auto invalid = audio.submitRequest();
    invalid.setBuffer(invalidLease.results().getBuffer());
    invalid.setLease(invalidLease.results().getLease());
    invalid.setFrames(0);
    check((co_await invalid.send()).status() == SystemCallError::kInvalid, "zero frames accepted");
    auto consumedLease = audio.discardRequest();
    consumedLease.setBuffer(invalidLease.results().getBuffer());
    consumedLease.setLease(invalidLease.results().getLease());
    check((co_await consumedLease.send()).status() == SystemCallError::kInvalid,
          "invalid-frame submission did not consume its lease");
    check((co_await configure(48000, 2)).status() == SystemCallError::kNotReady,
          "duplicate configuration accepted");
    auto volume = audio.volumeRequest();
    volume.setGain(65537);
    check((co_await volume.send()).status() == SystemCallError::kInvalid,
          "gain above unity accepted");
    volume = audio.volumeRequest();
    volume.setGain(32768);
    check((co_await volume.send()).ok(), "volume failed");

    struct Lease {
      uint32_t buffer;
      uint64_t token;
    };
    std::vector<Lease> leases;
    for (uint32_t index = 0; index < count; ++index) {
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok()) {
        check(false, "pool exhausted early");
        co_return false;
      }
      auto lease = acquired.results();
      check(lease.getCapacityFrames() == frames && lease.getOffset() <= size &&
                uint64_t{frames} * 2 <= size - lease.getOffset(),
            "lease outside pool");
      leases.push_back({lease.getBuffer(), lease.getLease()});
    }
    check((co_await audio.acquireRequest().send()).status() == SystemCallError::kNotReady,
          "pool exhaustion did not apply backpressure");
    auto discard = audio.discardRequest();
    discard.setBuffer(leases[0].buffer);
    discard.setLease(leases[0].token);
    check((co_await discard.send()).ok(), "discard failed");
    auto replacement = co_await audio.acquireRequest().send();
    if (!replacement.ok()) {
      check(false, "discard did not return buffer");
      co_return false;
    }
    discard = audio.discardRequest();
    discard.setBuffer(leases[0].buffer);
    discard.setLease(leases[0].token);
    check((co_await discard.send()).status() == SystemCallError::kInvalid, "stale lease accepted");
    leases[0] = {replacement.results().getBuffer(), replacement.results().getLease()};
    // A second connection with a different format shares the configured output.
    auto second = co_await base::openService(executor, "audio");
    if (!second.ok()) {
      check(false, "second connection failed");
      co_return false;
    }
    base::Channel secondChannel = second.handles.service.take();
    base::rpc::Client secondTransport(executor, std::move(secondChannel), rpc::Audio::kInterfaceId);
    rpc::Audio::Client other(secondTransport);
    secondTransport.start();
    auto secondConfigure = other.configureRequest();
    secondConfigure.setSampleRate(44100);
    secondConfigure.setChannels(2);
    auto secondConfigured = co_await secondConfigure.send();
    check(secondConfigured.ok(), "concurrent stream configuration failed");
    base::Pageset secondPages;
    base::Vmar secondMapping;
    std::deque<rpc::Audio::SubmitSend> pending;
    if (secondConfigured.ok()) {
      secondPages = secondConfigured.handles.pages.take();
      auto secondSize = secondPages.size();
      secondMapping = base::Vmar::reserve(kCurrentAddressSpace, secondSize);
      auto *samples = reinterpret_cast<uint8_t *>(
          secondMapping.map(secondPages, secondSize, MemoryPermissions::kReadWrite));
      memset(samples, 0, secondSize);
      auto acquired = co_await other.acquireRequest().send();
      if (acquired.ok()) {
        std::atomic_thread_fence(std::memory_order_release);
        auto submit = other.submitRequest();
        submit.setBuffer(acquired.results().getBuffer());
        submit.setLease(acquired.results().getLease());
        submit.setFrames(1024);
        pending.push_back(submit.send());
      } else {
        check(false, "second acquisition failed");
      }
    }
    std::atomic_thread_fence(std::memory_order_release);
    for (auto lease : leases) {
      auto submit = audio.submitRequest();
      submit.setBuffer(lease.buffer);
      submit.setLease(lease.token);
      submit.setFrames(frames);
      pending.push_back(submit.send());
    }
    auto drain = audio.drainRequest().send();
    check((co_await audio.acquireRequest().send()).status() == SystemCallError::kNotReady,
          "acquire during drain accepted");
    check((co_await drain).ok(), "drain failed");
    while (!pending.empty()) {
      check((co_await pending.front()).ok(), "mixed input did not complete");
      pending.pop_front();
    }
    // A client can submit and await a single frame without providing lookahead or first calling
    // drain. Its buffer may be reused while the resampler owns the remaining delayed output.
    auto tiny = co_await audio.acquireRequest().send();
    if (tiny.ok()) {
      auto lease = tiny.results();
      pcm[lease.getOffset()] = 0xe0;
      pcm[lease.getOffset() + 1] = 0x2e; // 12000, mono S16LE.
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(lease.getBuffer());
      submit.setLease(lease.getLease());
      submit.setFrames(1);
      check((co_await submit.send()).ok(), "single-frame submission waited for future input");
      auto reuse = co_await audio.acquireRequest().send();
      check(reuse.ok(), "completed single-frame input did not release pool space");
      if (reuse.ok()) {
        pcm[reuse.results().getOffset()] = pcm[reuse.results().getOffset() + 1] = 0;
        auto discard = audio.discardRequest();
        discard.setBuffer(reuse.results().getBuffer());
        discard.setLease(reuse.results().getLease());
        check((co_await discard.send()).ok(), "unused writable lease did not discard");
      }
      check((co_await audio.drainRequest().send()).ok(), "drain after completed input failed");
    } else {
      check(false, "single-frame acquisition failed");
    }
    if (secondConfigured.ok()) {
      check((co_await other.drainRequest().send()).ok(), "second drain failed");
      check((co_await other.stopRequest().send()).ok(), "second stop failed");
    }
    secondTransport.stop();
    auto acquired = co_await audio.acquireRequest().send();
    if (acquired.ok()) {
      auto submit = audio.submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(frames);
      auto waiting = submit.send();
      auto draining = audio.drainRequest().send();
      check((co_await audio.stopRequest().send()).ok(), "stop failed");
      check((co_await draining).status() == SystemCallError::kCanceled,
            "stop did not cancel drain");
      auto result = co_await waiting;
      check(result.ok() || result.status() == SystemCallError::kCanceled,
            "unexpected stopped submission result");
    } else {
      check(false, "acquisition after drain failed");
    }
    mapping = {};
    pages = {};
    auto restarted = co_await configure(48000, 2);
    check(restarted.ok(), "reconfiguration after stop failed");
    if (restarted.ok()) {
      base::Pageset restartedPages = restarted.handles.pages.take();
      auto stale = audio.submitRequest();
      stale.setBuffer(leases[0].buffer);
      stale.setLease(leases[0].token);
      stale.setFrames(1);
      check((co_await stale.send()).status() == SystemCallError::kInvalid,
            "old session lease accepted");
      // Closing the owning connection must release the device without a stop request.
      transport.close();
      auto reopened = co_await base::openService(executor, "audio");
      if (!reopened.ok()) {
        check(false, "connection after disconnect failed");
        co_return false;
      }
      base::Channel newChannel = reopened.handles.service.take();
      base::rpc::Client newTransport(executor, std::move(newChannel), rpc::Audio::kInterfaceId);
      rpc::Audio::Client next(newTransport);
      newTransport.start();
      auto fresh = next.configureRequest();
      fresh.setSampleRate(48000);
      fresh.setChannels(2);
      auto freshConfigured = co_await fresh.send();
      check(freshConfigured.ok(), "disconnect did not release the stream/device");
      if (freshConfigured.ok()) {
        base::Pageset freshPages = freshConfigured.handles.pages.take();
        check((co_await next.stopRequest().send()).ok(), "fresh stop failed");
      }
      newTransport.stop();
    }
    co_await exerciseInterruptions(executor, failures);
    co_await exerciseLatency(executor, failures);
    co_await exerciseHold(executor, failures);
    if (std::atoi(base::commandLineOption("audiodevices").value_or("1").c_str()) >= 2) {
      co_await exerciseChoice(executor, failures);
    }
    co_return true;
  };
  try {
    co_await tests();
  } catch (const std::exception &error) {
    printf("Audio: %s\n", error.what());
    ++failures;
  }
  transport.stop();
  executor.stop();
}
} // namespace desktop::audio_test
int useAudio() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  int failures = 0;
  executor.spawn(desktop::audio_test::exercise(executor, failures));
  executor.run();
  executor.drain();
  return failures;
}
