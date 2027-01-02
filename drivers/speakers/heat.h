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
#pragma once

// How hot a speaker's coil and magnet get from the power it is given. See
// drivers/speakers/README.md.
namespace desktop::speakers {
// What a speaker does with power, in ohms, watts, seconds and degrees Celsius.
struct Coil {
  double ohms;

  // How much hotter than the magnet a watt makes the coil in the end, and than the room the magnet,
  // and how long each takes to be most of the way there.
  double coilRise;
  double magnetRise;
  double coilTime;
  double magnetTime;

  // What neither may be hotter than.
  double limit;
};

class Heat {
public:
  // `start` is how hot the coil is, which has been so for a while.
  Heat(const Coil &coil, double room, double start);

  // It is given `watts` for a moment, much shorter than the coil's time.
  void step(double watts, double seconds);

  // It is given nothing for any time.
  void rest(double seconds);

  double coil() const { return coilAt_; }
  double magnet() const { return magnetAt_; }
  double hottest() const { return (coilAt_ > magnetAt_) ? coilAt_ : magnetAt_; }

  // The other's, where that is hotter.
  void raise(const Heat &other);

private:
  Coil coil_;
  double room_;
  double coilAt_;
  double magnetAt_;
};
} // namespace desktop::speakers
