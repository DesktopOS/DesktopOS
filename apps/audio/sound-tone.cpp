/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
#include <base/vmar.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

namespace desktop::audio_diagnostic {
base::Task play(base::Executor &executor, rpc::ServiceRegistry::Client &registry, unsigned seconds,
                int &exitCode) {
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
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    finish("cannot configure playback; attach a sound device with tools/run.py --audio coreaudio");
    co_return;
  }
  uint32_t frames = std::min<uint32_t>(1024, configured.results().getMaxFrames());
  unsigned depth = std::min<unsigned>(4, configured.results().getQueueBuffers());
  printf("Playing a 440 Hz stereo tone for %u second(s) at %u Hz.\n", seconds, rate);
  fflush(stdout);
  auto poolSize = configured.results().getSize();
  base::Pageset pages{
      base::PagesetRef(configured.handles.pages.release(), static_cast<size_t>(poolSize))};
  if (!poolSize || poolSize > SIZE_MAX) {
    finish("invalid PCM pool size");
    co_return;
  }
  base::Vmar mapping;
  uint8_t *pool = nullptr;
  try {
    mapping = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(poolSize));
    pool = reinterpret_cast<uint8_t *>(mapping.map(pages, static_cast<size_t>(poolSize),
                                                   MemoryPermissions::kReadWrite,
                                                   MemoryCache::kWriteBack, 0, mapping.start()));
  } catch (const std::exception &) {
    finish("cannot map PCM pool");
    co_return;
  }
  std::deque<rpc::Audio::SubmitSend> pending;
  uint64_t sample = 0;
  auto enqueue = [&]() -> base::Async<bool> {
    auto acquired = co_await audio.acquireRequest().send();
    if (!acquired.ok())
      co_return false;
    auto lease = acquired.results();
    auto offset = lease.getOffset();
    if (lease.getCapacityFrames() < frames || offset > poolSize || frames * 4 > poolSize - offset)
      co_return false;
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
    pending.push_back(submit.send());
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
  // Several input buffers stay queued while the service independently paces the device.
  while (!pending.empty()) {
    auto played = co_await pending.front();
    pending.pop_front();
    if (!played.ok()) {
      finish("PCM playback failed");
      co_return;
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
  printf("Playback complete: %llu PCM frames consumed.\n", static_cast<unsigned long long>(sample));
  base::logInfo("sound-tone: complete, %llu PCM frames consumed at %u Hz.",
                static_cast<unsigned long long>(sample), rate);
  exitCode = 0;
  executor.stop();
}
} // namespace desktop::audio_diagnostic

int main(int argc, char *argv[], char *[]) {
  unsigned seconds = 2;
  if (argc > 2) {
    fprintf(stderr, "usage: sound-tone [seconds: 1..60]\n");
    return 1;
  }
  if (argc == 2) {
    char *end;
    auto value = strtoul(argv[1], &end, 10);
    if (!argv[1][0] || *end || value < 1 || value > 60) {
      fprintf(stderr, "usage: sound-tone [seconds: 1..60]\n");
      return 1;
    }
    seconds = static_cast<unsigned>(value);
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
  executor.spawn(desktop::audio_diagnostic::play(executor, services, seconds, exitCode));
  executor.run();
  return exitCode;
}
