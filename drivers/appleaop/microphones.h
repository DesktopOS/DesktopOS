/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The built-in microphones of a Mac
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the AOP audio driver of Asahi Linux, sound/soc/apple/aop_audio.rs, under its MIT
 * license. Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// What the always-on processor of a Mac is told about its microphones, and what is made of their
// samples. Kept apart from the driver so it can be tested on the build machine. See
// drivers/audio.md#a-macs-microphones.
namespace desktop::apple_aop {
// Its service for sound.
constexpr char kAudioService[] = "aop-audio";

// Changes what the boot loader left for the processor to read as it starts to what this driver
// expects of it. False, with nothing changed, if it is not the list it should be.
bool prepare(std::span<uint8_t> arguments);

using Message = std::vector<uint8_t>;

// The calls that set the microphones up once it has started, in order.
std::vector<Message> setUp();

// The calls that turn them on and off. What records them has to run between the two of the second.
// `number` is one more for each call.
enum class Power { kOff, kReady, kOn, kReadyAgain };
Message turn(Power power, uint32_t number);

// A frame is a sample of each microphone, a 32-bit number in floating point where full scale is 1.
constexpr uint32_t kMicrophones = 3;
constexpr uint32_t kFrameBytes = kMicrophones * sizeof(float);
constexpr uint32_t kRate = 48000;

// Makes one microphone of them.
class Mixer {
public:
  void reset() { *this = Mixer(); }
  int16_t mix(const float (&frame)[kMicrophones]);

private:
  // The last sample before and after what is too low to hear was taken out.
  float before_ = 0;
  float after_ = 0;
};
} // namespace desktop::apple_aop
