/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Manual PCM playback diagnostic
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/thread.h>
#include <base/vmar.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string_view>

namespace desktop::audio_diagnostic {
base::Task play(base::Executor &executor, rpc::ServiceRegistry::Client &registry, unsigned seconds,
                bool interactive, int &exitCode) {
  auto finish = [&](const char *message) {
    fprintf(stderr, "sound-tone: %s\n", message);
    base::logWarning("sound-tone: %s", message);
    executor.stop();
  };
  auto open = registry.openRequest();
  open.setName("audio");
  auto opened = co_await open.send();
  if (!opened.ok()) {
    finish("cannot open Audio service");
    co_return;
  }
  base::Channel audioChannel = opened.handles.service.take();
  base::rpc::Client transport(executor, std::move(audioChannel), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();
  constexpr uint32_t rate = 48000;
  auto configure = audio.configureRequest();
  configure.setSampleRate(rate);
  configure.setChannels(2);
  configure.setLatency(interactive ? ::Audio::Latency::INTERACTIVE : ::Audio::Latency::PLAYBACK);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    finish((configured.status() == SystemCallError::kNotFound) ? "there is nothing to play through"
                                                               : "cannot configure playback");
    co_return;
  }
  // Two of the service's periods stay queued, a buffer holding one where it is long enough.
  auto results = configured.results();
  auto period = (uint64_t{results.getOutputPeriodFrames()} * rate + results.getOutputRate() - 1) /
                std::max(results.getOutputRate(), 1u);
  auto frames =
      static_cast<uint32_t>(std::clamp<uint64_t>(period, 1, std::max(results.getMaxFrames(), 1u)));
  auto depth = std::min<uint64_t>((2 * period + frames - 1) / frames, results.getQueueBuffers());
  printf("Playing a 440 Hz stereo tone for %u second(s) at %u Hz.\n", seconds, rate);
  fflush(stdout);
  base::Pageset pages{configured.handles.pages.release()};
  auto poolSize = pages.size();
  if (!poolSize) {
    finish("invalid PCM pool size");
    co_return;
  }
  base::Vmar mapping;
  uint8_t *pool = nullptr;
  try {
    mapping = base::Vmar::reserve(kCurrentAddressSpace, poolSize);
    pool = reinterpret_cast<uint8_t *>(mapping.map(pages, poolSize, MemoryPermissions::kReadWrite,
                                                   MemoryCache::kWriteBack, 0, mapping.start()));
  } catch (const std::exception &) {
    finish("cannot map PCM pool");
    co_return;
  }
  struct Submitted {
    rpc::Audio::SubmitSend send;
    base::MonotonicClock::time_point made;
  };
  std::deque<Submitted> pending;
  uint64_t sample = 0;
  auto enqueue = [&]() -> base::Async<bool> {
    auto acquired = co_await audio.acquireRequest().send();
    if (!acquired.ok())
      co_return false;
    auto lease = acquired.results();
    auto offset = lease.getOffset();
    if (lease.getCapacityFrames() < frames || offset > poolSize || frames * 4 > poolSize - offset)
      co_return false;
    auto made = base::MonotonicClock::now();
    auto *pcm = pool + offset;
    for (uint32_t frame = 0; frame < frames; ++frame, ++sample) {
      int16_t value =
          static_cast<int16_t>(std::sin(sample * (2 * 3.141592653589793 * 440 / rate)) * 4000);
      // Explicit little-endian encoding keeps the diagnostic independent of host byte order.
      for (unsigned channel = 0; channel < 2; ++channel) {
        pcm[frame * 4 + channel * 2] = static_cast<uint16_t>(value) & 255;
        pcm[frame * 4 + channel * 2 + 1] = static_cast<uint16_t>(value) >> 8;
      }
    }
    std::atomic_thread_fence(std::memory_order_release);
    auto submit = audio.submitRequest();
    submit.setBuffer(lease.getBuffer());
    submit.setLease(lease.getLease());
    submit.setFrames(frames);
    pending.push_back({submit.send(), made});
    // The writable lease is consumed here. No PCM pointer is kept across submission; only an
    // asynchronous mixer reply remains. A later acquire grants a fresh writable lease.
    co_return true;
  };
  auto periods = (uint64_t(seconds) * rate + frames - 1) / frames;
  uint64_t submitted = 0;
  while (submitted < periods && pending.size() < depth) {
    if (!co_await enqueue()) {
      finish("cannot acquire PCM buffer");
      co_return;
    }
    ++submitted;
  }
  // Several input buffers stay queued while the service independently paces the device. What was
  // queued before it started waited for that too, so it is not counted.
  std::chrono::duration<double, std::milli> total{}, longest{};
  uint64_t completed = 0, counted = 0;
  while (!pending.empty()) {
    auto played = co_await pending.front().send;
    auto made = pending.front().made;
    pending.pop_front();
    if (!played.ok()) {
      finish("PCM playback failed");
      co_return;
    }
    if (++completed > depth) {
      std::chrono::duration<double, std::milli> heard =
          base::MonotonicClock::now() - made +
          std::chrono::microseconds(played.results().getLatency());
      total += heard;
      longest = std::max(longest, heard);
      ++counted;
    }
    if (submitted < periods) {
      if (!co_await enqueue()) {
        finish("cannot acquire PCM buffer");
        co_return;
      }
      ++submitted;
    }
  }
  auto drained = co_await audio.drainRequest().send();
  if (!drained.ok()) {
    finish("cannot drain playback");
    co_return;
  }
  auto stopped = co_await audio.stopRequest().send();
  if (!stopped.ok()) {
    finish("cannot release playback");
    co_return;
  }
  // STOP revoked the shared pages. Release the local mapping without touching its samples.
  pool = nullptr;
  mapping = {};
  pages = {};
  if (counted) {
    printf("Heard %.1f ms after it was made, %.1f ms at the longest.\n", total.count() / counted,
           longest.count());
  }
  printf("Playback complete: %llu PCM frames consumed.\n", static_cast<unsigned long long>(sample));
  base::logInfo("sound-tone: complete, %llu PCM frames consumed at %u Hz.",
                static_cast<unsigned long long>(sample), rate);
  exitCode = 0;
  executor.stop();
}
} // namespace desktop::audio_diagnostic

int main(int argc, char *argv[], char *[]) {
  unsigned seconds = 2;
  auto interactive = (argc > 1) && (std::string_view(argv[1]) == "--interactive");
  auto given = argc - (interactive ? 2 : 1);
  char *end = nullptr;
  auto value = given ? strtoul(argv[argc - 1], &end, 10) : seconds;
  if ((given > 1) || (given && (!argv[argc - 1][0] || *end)) || (value < 1) || (value > 60)) {
    fprintf(stderr, "usage: sound-tone [--interactive] [seconds: 1..60]\n");
    return 1;
  }
  seconds = static_cast<unsigned>(value);
  if (interactive) {
    (void)desktop::base::threadSetLatency(desktop::ThreadLatency::kInteractive);
  }
  auto registry = desktop::base::connectRegistry();
  if (!registry.valid()) {
    fprintf(stderr, "sound-tone: no service registry\n");
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid())
    return 1;
  desktop::base::rpc::Client transport(executor, std::move(registry),
                                       desktop::rpc::ServiceRegistry::kInterfaceId);
  desktop::rpc::ServiceRegistry::Client services(transport);
  transport.start();
  int exitCode = 1;
  executor.spawn(
      desktop::audio_diagnostic::play(executor, services, seconds, interactive, exitCode));
  executor.run();
  return exitCode;
}
