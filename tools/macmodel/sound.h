/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the headphone jack and the microphones
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// The laptop's headphone jack, with a headset in it: the codec and the I2C controller it is on, the
// port that sends it sound, and the port's DMA controller, clock and IOMMUs. Its speakers, on two
// other ports (speakers.h), and its built-in microphones, behind the always-on processor. README.md
// says what there is to hear.
namespace desktop::macmodel {
// Whether a register is one of these devices'. A mailbox's message is 64 bits, and every other
// register 32.
bool isSound(uint64_t address);
uint64_t readSound(uint64_t address, bool wide);
void writeSound(uint64_t address, uint64_t value, bool wide);

// Moves what has been played and recorded since. To be called at the time it returns, as
// `nanoseconds` has it, or at any time if that is zero.
uint64_t advanceSound();

// A register of the ports, or of what connects them to the DMA controller, or of a clock.
uint32_t soundRegister(uint64_t address);

// The ports, and what is behind them, as they are when they get power.
void resetSound();

// Whether the codec holds its pin low, which is pin kJackPin of the larger pin controller's, and
// the pin of the smaller one's that holds it in reset when low.
constexpr uint32_t kJackPin = 180;
constexpr uint32_t kJackResetPin = 4;
bool jackInterrupts();
} // namespace desktop::macmodel
