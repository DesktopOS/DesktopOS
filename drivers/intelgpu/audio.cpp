/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Intel display engine's part in sound
 *   Desktop Drivers
 **********************************************************/
#include "audio.h"

#include "registers.h"
#include "wait.h"

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;
using namespace reg;

// AUD_FREQ_CNTRL on display 12 and later (AUD_FREQ_GEN12): the codec's link at 96 MHz.
constexpr uint32_t kFrequency = 0x8010;
// How long the wake signal is held each way (intel_audio_component_codec_wake_override).
constexpr auto kWakeHeld = 1ms;
// The time stamps' M; their N is as many of the core clock's cycles, over 24 MHz.
constexpr uint32_t kStampM = 60;
constexpr uint32_t kStampKhz = 24'000;
} // namespace

void Audio::power() {
  mmio_.write(kAudioFrequency, kFrequency);
  mmio_.modify(kAudioPinBuffer, 0, kAudioPinBufferEnable);
}

base::Async<bool> Audio::wake(bool on) {
  mmio_.modify(kAudioChicken, kAudioCodecWake, 0);
  co_await sleepFor(executor_, kWakeHeld);
  if (on) {
    mmio_.modify(kAudioChicken, 0, kAudioCodecWake);
    co_await sleepFor(executor_, kWakeHeld);
  }
  co_return true;
}

// hsw_audio_codec_enable: the display present to the codec, whose description the drivers pass each
// other rather than in the hardware's buffer, and the time stamps' N and M worked out by the
// hardware. Without compression the early blanking needs no other setting (enable_audio_dsc_wa).
base::Async<bool> Audio::start(Pipe &pipe) {
  auto index = pipe.index();
  mmio_.modify(kAudioBackEnd, 0, audioEarlyBlank(index));
  mmio_.modify(kAudioPins, 0, audioOutputEnable(index));
  co_await pipe.waitFrame();
  mmio_.modify(kAudioPins, audioDescriptionValid(index), 0);
  mmio_.modify(audioConfiguration(index), kAudioClockMask | kAudioProgramN, kAudioDisplayPort);
  co_return true;
}

// hsw_audio_codec_disable.
base::Async<bool> Audio::stop(Pipe &pipe) {
  auto index = pipe.index();
  mmio_.modify(audioConfiguration(index), kAudioNMask, kAudioProgramN | kAudioDisplayPort);
  mmio_.modify(kAudioPins, audioDescriptionValid(index), 0);
  co_await pipe.waitFrame();
  co_await pipe.waitFrame();
  mmio_.modify(kAudioPins, audioOutputEnable(index), 0);
  co_return true;
}

void Audio::clockChanging() { mmio_.modify(kAudioStampM, kAudioStampEnable, 0); }

void Audio::clockChanged(uint32_t khz) {
  mmio_.write(kAudioStampN, static_cast<uint32_t>(uint64_t{khz} * kStampM / kStampKhz));
  mmio_.write(kAudioStampM, kStampM | kAudioStampEnable);
}
} // namespace desktop::intel_gpu
