/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's speakers
 *   Test Suite
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <audio.capnp.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <numbers>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <string>

// Plays through the Mac model's speakers (tools/macmodel/README.md), which the driver offers only
// with macspeakers=1, and then has them measure nothing, after which they have to be gone and sound
// has to go on through what is left (drivers/audio.md#a-macs-speakers).
namespace desktop::speaker_test {
namespace {
constexpr const char *kSpeakers = "mac:speakers";

// What tools/run.py reads on the console to break the model's speakers.
constexpr const char *kBreak = "MAC-SPEAKERS break";

class Test {
public:
  explicit Test(base::Executor &executor) : executor_(executor) {}
  int failures() const { return failures_; }

  base::Task run() {
    (void)co_await exercise();
    executor_.stop();
  }

private:
  bool check(bool okay, const char *message) {
    if (!okay) {
      printf("Speakers: %s\n", message);
      ++failures_;
    }
    return okay;
  }

  base::Async<bool> pause(uint32_t milliseconds) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::milliseconds(milliseconds));
    co_return (co_await base::Awaitable(executor_, timer.handle())) == SystemCallError::kSuccess;
  }

  base::Async<bool> configure(rpc::Audio::Client &audio) {
    auto configure = audio.configureRequest();
    configure.setSampleRate(48000);
    configure.setChannels(2);
    auto configured = co_await configure.send();
    if (!configured.ok()) {
      co_return false;
    }
    mapping_ = {};
    pages_ = configured.handles.pages.take();
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, pages_.size());
    pcm_ = reinterpret_cast<uint8_t *>(
        mapping_.map(pages_, pages_.size(), MemoryPermissions::kReadWrite));
    frames_ = configured.results().getMaxFrames();
    queue_ = configured.results().getQueueBuffers();
    co_return true;
  }

  // Plays a low and a high tone together, which reach both kinds of speaker, near full scale.
  base::Async<bool> play(rpc::Audio::Client &audio, uint32_t milliseconds) {
    std::deque<rpc::Audio::SubmitSend> sent;
    auto okay = true;
    for (uint32_t played = 0; played < milliseconds * 48; played += frames_) {
      if (sent.size() == queue_) {
        okay = (co_await sent.front()).ok() && okay;
        sent.pop_front();
      }
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok()) {
        co_return false;
      }
      auto *samples = reinterpret_cast<int16_t *>(pcm_ + acquired.results().getOffset());
      for (uint32_t frame = 0; frame < frames_; ++frame, ++at_) {
        auto turn = 2 * std::numbers::pi * (at_ % 48000) / 48000;
        auto sample = 14000 * (std::sin(turn * 300) + std::sin(turn * 3000));
        samples[frame * 2] = samples[frame * 2 + 1] = static_cast<int16_t>(sample);
      }
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(frames_);
      sent.push_back(submit.send());
    }
    for (auto &each : sent) {
      okay = (co_await each).ok() && okay;
    }
    co_return okay;
  }

  base::Async<bool> exercise() {
    auto opened = co_await base::openService(executor_, "audio");
    if (!check(opened.ok(), "the audio service did not open")) {
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Audio::kInterfaceId);
    rpc::Audio::Client audio(transport);
    transport.start();

    // Which output plays, the first that is another than the speakers, and whether those are there.
    std::string playing;
    std::string other;
    auto lists = [&]() -> base::Async<bool> {
      auto listed = co_await audio.outputsRequest().send();
      auto has = false;
      if (listed.ok()) {
        playing = listed.results().getPlaying().cStr();
        other.clear();
        for (auto output : listed.results().getOutputs()) {
          if (output.getIdentity() == kSpeakers) {
            has = true;
          } else if (other.empty()) {
            other = output.getIdentity().cStr();
          }
        }
      }
      co_return has;
    };
    auto choose = [&](const std::string &identity) {
      auto request = audio.chooseOutputRequest();
      request.setIdentity(identity.c_str());
      return request.send();
    };
    auto wanted = base::commandLineOption("macspeakers") == "1";
    auto there = co_await lists();

    // The service may have started just now, and asks the devices first.
    for (auto tries = 0; wanted && !there && (tries < 50); ++tries) {
      (void)co_await pause(100);
      there = co_await lists();
    }
    if (!wanted || !there) {
      check(!wanted, "the speakers are not listed");
      check(!there, "the speakers are listed without macspeakers=1");
      base::logInfo("Skipping the speakers: only the Mac model has them, with macspeakers=1.");
      transport.stop();
      co_return true;
    }

    // An earlier run may have left the speakers chosen.
    check((co_await choose(other)).ok(), "the headphones were not chosen");

    // Nothing can be told of measurements while it is quiet.
    auto volume = co_await audio.masterVolumeRequest().send();
    check(volume.ok(), "the volume could not be read");
    auto louder = audio.setMasterVolumeRequest();
    louder.setPercent(100);
    check((co_await louder.send()).ok(), "the volume could not be set");
    check(co_await configure(audio), "a stream was not configured");

    // Twice, since the amplifiers are turned off once no stream is left. The model stops the run if
    // one is used as it must not be.
    check((co_await choose(kSpeakers)).ok(), "the speakers were not chosen");
    check(co_await play(audio, 1500), "the speakers did not play");
    check((co_await audio.drainRequest().send()).ok(), "the speakers did not finish");
    check(co_await lists() && (playing == kSpeakers), "the speakers stopped being what plays");
    check((co_await audio.stopRequest().send()).ok(), "the stream on the speakers did not stop");
    (void)co_await pause(500);
    check(co_await configure(audio), "a stream was not configured again");
    check(co_await play(audio, 500), "the speakers did not play again");

    // They measure nothing from here on, which the driver has to take for a fault.
    base::logInfo("%s", kBreak);
    auto gone = false;
    for (auto tries = 0; !gone && (tries < 20); ++tries) {
      check(co_await play(audio, 250), "sound did not go on without the speakers");
      gone = !co_await lists();
    }
    check(gone, "the speakers stayed once they measured nothing");
    check(playing == other, "the headphones do not play once the speakers are gone");
    check(co_await play(audio, 250), "nothing plays once the speakers are gone");
    check((co_await audio.stopRequest().send()).ok(), "the stream did not stop");
    (void)co_await choose(other);
    if (volume.ok()) {
      auto restored = audio.setMasterVolumeRequest();
      restored.setPercent(volume.results().getPercent());
      (void)co_await restored.send();
      auto muted = audio.setMasterMutedRequest();
      muted.setMuted(volume.results().getMuted());
      (void)co_await muted.send();
    }
    transport.stop();
    co_return true;
  }

  base::Executor &executor_;
  uint64_t at_ = 0;

  // The stream's memory, and how many buffers of how many frames it has.
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *pcm_ = nullptr;
  uint32_t frames_ = 0;
  size_t queue_ = 0;
  int failures_ = 0;
};
} // namespace
} // namespace desktop::speaker_test

int useMacSpeakers() {
  using namespace desktop;
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  speaker_test::Test test(executor);
  executor.spawn(test.run());
  executor.run();
  executor.drain();
  return test.failures();
}
