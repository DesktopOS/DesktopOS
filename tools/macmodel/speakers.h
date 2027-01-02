/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The speakers
 *   The Mac Model
 **********************************************************/
#pragma once
#include <stdint.h>

// The laptop's six speakers and the amplifier of each, which are on two I2C controllers and the
// pins of two sound ports (sound.h). A speaker is a resistance here. An amplifier used as the
// laptop's would be damaged by, or its speaker, stops the run.
namespace desktop::macmodel {
// Whether anything ever let the amplifiers run. Nothing else of the speakers' may be used before.
bool speakersWanted();

// The registers of the two I2C controllers.
bool isAmplifierBus(uint64_t address);
uint32_t readAmplifierBus(uint64_t address);
void writeAmplifierBus(uint64_t address, uint32_t value);

// Whether the port they are on plays, and takes in what they measure, which has to be as the
// amplifiers are told.
bool speakersPlay();
bool speakersMeasure();

// The next frames of a sample of 32 bits for each speaker, and of two of 16 bits that each has
// measured: its current and its voltage.
void playSpeakers(const uint32_t *samples, uint32_t frames);
void measureSpeakers(uint32_t *samples, uint32_t frames, uint64_t frame);

// They measure silence from now on, whatever they play.
void breakSpeakers();
} // namespace desktop::macmodel
