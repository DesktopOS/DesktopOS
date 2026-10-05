/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstdio>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <settings/registry.h>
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
  base::Channel registryChannel{base::ChannelRef(registryOpened.handles.service)};
  base::rpc::Client registryTransport(executor, registryChannel.handle(),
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
    bool required = base::commandLineOption("audiotest") == "required";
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
  base::Channel channel{base::ChannelRef(opened.handles.device)};
  base::rpc::Client transport(executor, channel.handle(), rpc::AudioOutput::kInterfaceId);
  rpc::AudioOutput::Client output(transport);
  transport.start();
  auto described = co_await output.infoRequest().send();
  if (!described.ok()) {
    check(false, "output info failed");
    co_return false;
  }
  auto minimum = described.results().getMinPeriodFrames();
  auto frames = described.results().getMaxPeriodFrames();
  auto depth = described.results().getQueuePeriods();
  auto rates = described.results().getSampleRates();
  if (!minimum || minimum > frames || frames > 16384 || !depth || depth > 32 || !rates.size()) {
    check(false, "invalid output capabilities");
    co_return false;
  }
  auto configure = [&](uint32_t period) {
    auto request = output.configureRequest();
    request.setSampleRate(rates[0]);
    request.setPeriodFrames(period);
    return request.send();
  };
  check((co_await configure(minimum - 1)).status() == SystemCallError::kInvalid,
        "period below minimum accepted");
  auto configured = co_await configure(frames);
  if (!configured.ok()) {
    check(false, "output configuration failed");
    co_return false;
  }
  auto size = configured.results().getSize();
  if (!size || size > 1024 * 1024) {
    check(false, "invalid output pool size");
    co_return false;
  }
  base::Pageset pages{base::PagesetRef(configured.handles.pages)};
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(size));
  auto *pcm = reinterpret_cast<uint8_t *>(
      mapping.map(pages, static_cast<size_t>(size), MemoryPermissions::kReadWrite));
  memset(pcm, 0, static_cast<size_t>(size));
  check(base::pagesetRevoke(pages.handle()) == SystemCallError::kAccess,
        "output client received revocation authority");
  check((co_await configure(frames)).status() == SystemCallError::kNotReady,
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
  auto next = co_await configure(frames);
  if (!next.ok()) {
    check(false, "output reconfiguration failed");
    co_return false;
  }
  base::Pageset nextPages{base::PagesetRef(next.handles.pages)};
  auto nextMapping =
      base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(next.results().getSize()));
  auto *nextPcm = reinterpret_cast<uint8_t *>(nextMapping.map(
      nextPages, static_cast<size_t>(next.results().getSize()), MemoryPermissions::kReadWrite));
  memset(nextPcm, 0, static_cast<size_t>(next.results().getSize()));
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
  // Exercise the smallest accepted period, and prove old leases cannot enter a new session.
  auto shortest = co_await configure(minimum);
  if (!shortest.ok()) {
    check(false, "minimum output period refused");
    co_return false;
  }
  base::Pageset shortestPages{base::PagesetRef(shortest.handles.pages)};
  auto old = output.discardRequest();
  old.setBuffer(leases[0].buffer);
  old.setLease(leases[0].token);
  check((co_await old.send()).status() == SystemCallError::kInvalid,
        "output accepted an old session lease");
  check((co_await output.stopRequest().send()).ok(), "minimum output period stop failed");
  transport.stop();
  registryTransport.stop();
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
  base::Channel channel{base::ChannelRef(opened.handles.service)};
  base::rpc::Client transport(executor, channel.handle(), rpc::Audio::kInterfaceId);
  rpc::Audio::Client audio(transport);
  transport.start();
  auto tests = [&]() -> base::Async<bool> {
    if (!co_await exerciseOutput(executor, failures))
      co_return false;
    // Master controls are independent of stream configuration and device availability.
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
      base::Channel controlChannel{base::ChannelRef(controlOpened.handles.service)};
      base::rpc::Client controlTransport(executor, controlChannel.handle(),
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
      timer.set(kSystemCallTimerRelative, delay);
      co_return (co_await base::Awaitable(executor, timer.handle())) == SystemCallError::kSuccess;
    };
    if (store) {
      auto saved = store->get("volume")->asNumber();
      auto target = saved == 75 ? 70.0 : 75.0;
      (void)co_await pause(600000);
      check((co_await setMaster(target)).ok(), "second master set failed");
      (void)co_await pause(600000);
      check(store->reload(error) && store->get("volume")->asNumber() == saved,
            "master volume saved before its rearmed delay");
      (void)co_await pause(600000);
      check(store->reload(error) && store->get("volume")->asNumber() == target,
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
    auto muted = co_await audio.masterVolumeRequest().send();
    check(muted.ok() && muted.results().getPercent() == 0, "master mute did not clamp to zero");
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
         {Step{50, true, 60}, Step{50, false, 40}, Step{35, true, 40}, Step{35, false, 30},
          Step{100, true, 100}, Step{0, false, 0}, Step{95, true, 100}, Step{5, false, 0},
          Step{29.9999999, false, 20}, Step{30.0000001, true, 40}}) {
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
    check((co_await setMaster(35)).ok(), "rapid master step setup failed");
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
    check((co_await setMaster(original)).ok(), "original master volume did not restore");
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
    auto size = configured.results().getSize();
    auto frames = configured.results().getMaxFrames();
    auto count = configured.results().getQueueBuffers();
    check(configured.results().getOutputRate() >= 8000 &&
              configured.results().getOutputRate() <= 192000 &&
              configured.results().getOutputPeriodFrames() > 0 &&
              configured.results().getOutputPeriodFrames() <= 1024,
          "invalid output mixing quantum");
    base::Pageset pages{base::PagesetRef(configured.handles.pages)};
    if (!size || size > uint64_t{1024} * 1024 || !frames || !count || count > 32) {
      check(false, "invalid pool metadata");
      co_return false;
    }
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(size));
    auto *pcm = reinterpret_cast<uint8_t *>(
        mapping.map(pages, static_cast<size_t>(size), MemoryPermissions::kReadWrite));
    memset(pcm, 0, static_cast<size_t>(size));
    check(base::pagesetRevoke(pages.handle()) == SystemCallError::kAccess,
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
    base::Channel secondChannel{base::ChannelRef(second.handles.service)};
    base::rpc::Client secondTransport(executor, secondChannel.handle(), rpc::Audio::kInterfaceId);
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
      secondPages = base::Pageset{base::PagesetRef(secondConfigured.handles.pages)};
      auto secondSize = static_cast<size_t>(secondConfigured.results().getSize());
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
      base::Pageset restartedPages{base::PagesetRef(restarted.handles.pages)};
      auto stale = audio.submitRequest();
      stale.setBuffer(leases[0].buffer);
      stale.setLease(leases[0].token);
      stale.setFrames(1);
      check((co_await stale.send()).status() == SystemCallError::kInvalid,
            "old session lease accepted");
      // Closing the owning connection must release the device without a stop request.
      transport.stop();
      channel = {};
      auto reopened = co_await base::openService(executor, "audio");
      if (!reopened.ok()) {
        check(false, "connection after disconnect failed");
        co_return false;
      }
      base::Channel newChannel{base::ChannelRef(reopened.handles.service)};
      base::rpc::Client newTransport(executor, newChannel.handle(), rpc::Audio::kInterfaceId);
      rpc::Audio::Client next(newTransport);
      newTransport.start();
      auto fresh = next.configureRequest();
      fresh.setSampleRate(48000);
      fresh.setChannels(2);
      auto freshConfigured = co_await fresh.send();
      check(freshConfigured.ok(), "disconnect did not release the stream/device");
      if (freshConfigured.ok()) {
        base::Pageset freshPages{base::PagesetRef(freshConfigured.handles.pages)};
        check((co_await next.stopRequest().send()).ok(), "fresh stop failed");
      }
      newTransport.stop();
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
