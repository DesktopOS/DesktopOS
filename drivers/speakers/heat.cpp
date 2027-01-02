/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   How hot a speaker is
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Asahi Linux's speakersafetyd 2.0.2, src/types.rs, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
 * of the Software, and to permit persons to whom the Software is furnished to do
 * so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#include "heat.h"

#include <algorithm>
#include <cmath>

namespace desktop::speakers {
Heat::Heat(const Coil &coil, double room, double start)
    : coil_(coil), room_(room), coilAt_(start),
      magnetAt_(room + (start - room) * coil.magnetRise / (coil.magnetRise + coil.coilRise)) {}

void Heat::step(double watts, double seconds) {
  auto toCoil = seconds / (coil_.coilTime + seconds);
  auto toMagnet = seconds / (coil_.magnetTime + seconds);
  auto coilEnd = magnetAt_ + watts * coil_.coilRise;
  auto magnetEnd = room_ + watts * coil_.magnetRise;
  coilAt_ += (coilEnd - coilAt_) * toCoil;
  magnetAt_ += (magnetEnd - magnetAt_) * toMagnet;
}

// The magnet cools to the room's temperature, and the coil to the magnet's.
void Heat::rest(double seconds) {
  auto coil = coilAt_ - room_;
  auto magnet = magnetAt_ - room_;
  auto follows = magnet / (1 - coil_.coilTime / coil_.magnetTime);
  auto slow = std::exp(-seconds / coil_.magnetTime);
  magnetAt_ = room_ + magnet * slow;
  coilAt_ = room_ + (coil - follows) * std::exp(-seconds / coil_.coilTime) + follows * slow;
}

void Heat::raise(const Heat &other) {
  coilAt_ = std::max(coilAt_, other.coilAt_);
  magnetAt_ = std::max(magnetAt_, other.magnetAt_);
}
} // namespace desktop::speakers
