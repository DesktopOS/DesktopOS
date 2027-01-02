/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The speakers of each computer
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Asahi Linux's speakersafetyd 2.0.2, conf/apple/j316.conf and
 * docs/speakers.txt, under its MIT license.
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
#include "protection.h"

#include <array>
#include <string_view>

// What is known of a computer's speakers and amplifiers, which their protection rests on. Only a
// computer that is here may have its speakers driven.
namespace desktop::speakers {
// Two woofers and a tweeter on each side, with an SN012776 each. Asahi Linux has those at 18.5 dB
// over a volt.
constexpr Coil kJ316Woofer{.ohms = 3.6,
                           .coilRise = 23,
                           .magnetRise = 40,
                           .coilTime = 5.6,
                           .magnetTime = 197.25,
                           .limit = 140};
constexpr Coil kJ316Tweeter{.ohms = 3.6,
                            .coilRise = 45,
                            .magnetRise = 50,
                            .coilTime = 1.3,
                            .magnetTime = 73.26,
                            .limit = 140};
constexpr std::array kJ316Speakers{
    Speaker{"Left Woofer 1", Range::kLow, 0, kJ316Woofer, 0, 1, 50},
    Speaker{"Right Woofer 1", Range::kLow, 1, kJ316Woofer, 2, 3, 50},
    Speaker{"Left Tweeter", Range::kHigh, 0, kJ316Tweeter, 4, 5, 800},
    Speaker{"Right Tweeter", Range::kHigh, 1, kJ316Tweeter, 6, 7, 800},
    Speaker{"Left Woofer 2", Range::kLow, 0, kJ316Woofer, 8, 9, 50},
    Speaker{"Right Woofer 2", Range::kLow, 1, kJ316Woofer, 10, 11, 50},
};

// The 16-inch MacBook Pro with an M1 Pro.
constexpr Machine kJ316{.speakers = kJ316Speakers,
                        .room = 50,
                        .gain = 15,
                        .measuredVolts = 14,
                        .measuredAmps = 3.75,
                        .measuredChannels = 12};

// By what its devicetree calls a computer, or nothing for one whose speakers are not known.
constexpr const Machine *machineFor(std::string_view identifier) {
  return (identifier == "dt:apple,j316s") ? &kJ316 : nullptr;
}
} // namespace desktop::speakers
