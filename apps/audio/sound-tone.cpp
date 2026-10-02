/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Manual PCM playback diagnostic
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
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
#include <device.capnp.h>
#include <device.rpc.h>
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
  open.setName("devices");
  auto opened = co_await open.send();
  if (!opened.ok()) {
    finish("cannot open Device Manager");
    co_return;
  }
  base::Channel devicesChannel{base::ChannelRef(opened.handles.service)};
  base::rpc::Client devicesTransport(executor, devicesChannel.handle(),
                                     rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(devicesTransport);
  devicesTransport.start();
  auto list = devices.listRequest();
  list.setClass("audio-output");
  auto listed = co_await list.send();
  if (!listed.ok() || !listed.results().getDevices().size()) {
    finish("no audio output; attach a virtio sound device with tools/run.py --audio coreaudio");
    co_return;
  }
  auto request = devices.openRequest();
  request.setName(listed.results().getDevices()[0]);
  auto output = co_await request.send();
  if (!output.ok()) {
    finish("cannot open audio output");
    co_return;
  }
  base::Channel audioChannel{base::ChannelRef(output.handles.device)};
  base::rpc::Client transport(executor, audioChannel.handle(), rpc::AudioOutput::kInterfaceId);
  rpc::AudioOutput::Client audio(transport);
  transport.start();
  auto info = co_await audio.infoRequest().send();
  if (!info.ok() || !info.results().getSampleRates().size()) {
    finish("cannot read playback capabilities");
    co_return;
  }
  auto rate = info.results().getSampleRates()[0];
  for (auto supported : info.results().getSampleRates())
    if (supported == 48000)
      rate = supported;
  uint32_t frames = std::min<uint32_t>(1024, info.results().getMaxPeriodFrames());
  unsigned depth = std::min<unsigned>(4, info.results().getQueuePeriods());
  if (!frames || !depth) {
    finish("invalid playback capabilities");
    co_return;
  }
  auto configure = audio.configureRequest();
  configure.setSampleRate(rate);
  configure.setPeriodFrames(frames);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    finish("cannot configure playback (device may be in use)");
    co_return;
  }
  printf("Playing a 440 Hz stereo tone for %u second(s) at %u Hz.\n", seconds, rate);
  fflush(stdout);
  auto poolSize = configured.results().getSize();
  base::Pageset pages{base::PagesetRef(configured.handles.pages, static_cast<size_t>(poolSize))};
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
  std::deque<rpc::AudioOutput::SubmitSend> pending;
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
    // asynchronous consumption reply remains. A later acquire grants a fresh writable lease.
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
  // Calls travel on one ordered channel: these submissions precede START without waiting for
  // their consumption replies, which cannot arrive until playback starts.
  auto started = co_await audio.startRequest().send();
  if (!started.ok()) {
    finish("cannot start playback");
    co_return;
  }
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
  desktop::base::rpc::Client transport(executor, registry.handle(),
                                       desktop::rpc::ServiceRegistry::kInterfaceId);
  desktop::rpc::ServiceRegistry::Client services(transport);
  transport.start();
  int exitCode = 1;
  executor.spawn(desktop::audio_diagnostic::play(executor, services, seconds, exitCode));
  executor.run();
  return exitCode;
}
