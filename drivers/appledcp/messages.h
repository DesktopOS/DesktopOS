/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's display coprocessor is told and asked
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the display driver of Asahi Linux, drivers/gpu/drm/apple, under its MIT license.
 * Copyright 2021 Alyssa Rosenzweig
 * Copyright The Asahi Linux Contributors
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
#include <stddef.h>
#include <stdint.h>

// The input and output of the functions the coprocessor and its driver call in each other, as the
// firmware of macOS 13.5 has them. Most are known from watching macOS, and what has no name here
// has no known meaning. A field that ends in `Null` says that the function is given no place to put
// the output of that name, and is left zero.
namespace desktop::apple_dcp {
#pragma pack(push, 1)
struct Rectangle {
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
};

// Surfaces are blended in order over the background.
constexpr size_t kSurfaces = 4;
constexpr size_t kMoreSurfaces = 5;

// What is to change at the next vertical update. `enabled` has a bit for each surface that changes,
// which goes away if it is given none, and one for the background.
constexpr uint32_t kBackground = 1u << 31;
struct Swap {
  uint64_t time1;
  uint64_t time2;
  uint8_t reserved0[0x20];
  uint64_t time3;
  uint8_t reserved1[0x18];
  uint32_t identifier;
  uint32_t surfaceIdentifiers[kSurfaces];
  Rectangle source[kSurfaces];
  uint32_t surfaceFlags[kSurfaces];
  uint32_t reserved2[kSurfaces];
  Rectangle destination[kSurfaces];
  uint32_t enabled;
  uint32_t completed;
  uint32_t background;
  uint8_t reserved3[0x1d7];
  uint64_t lightChanges;
  uint32_t light;
  uint8_t lightOn;
  uint8_t reserved4[0x174];
};
static_assert(offsetof(Swap, identifier) == 0x50);
static_assert(offsetof(Swap, source) == 0x64);
static_assert(offsetof(Swap, destination) == 0xc4);
static_assert(offsetof(Swap, enabled) == 0x104);
static_assert(offsetof(Swap, lightChanges) == 0x2e7);
static_assert(offsetof(Swap, light) == 0x2ef);
static_assert(offsetof(Swap, lightOn) == 0x2f3);
static_assert(sizeof(Swap) == 1128);

constexpr uint8_t kLightOn = 0x40;

// 'BGRA' and 'l10r' as numbers: 32 bits with blue in the lowest, in eight and in ten bits a
// component.
constexpr uint32_t kFormatBgra = 0x42475241;
constexpr uint32_t kFormatTenBits = 0x6c313072;

// What a surface's numbers mean: the display's own colors, which whoever draws converts to, and the
// curve of an ordinary picture.
constexpr uint8_t kColorsNative = 12;
constexpr uint8_t kCurveOrdinary = 13;

struct Plane {
  uint32_t width;
  uint32_t height;
  uint32_t base;
  uint32_t offset;
  uint32_t stride;
  uint32_t size;
  uint16_t tileSize;
  uint8_t tileWidth;
  uint8_t tileHeight;
  uint8_t reserved0[0xd];
  uint8_t layout;
  uint8_t reserved1[0x26];
};

constexpr size_t kPlanes = 3;
struct Surface {
  uint8_t tiled;
  uint8_t mayTear;
  uint8_t premultiplied;
  uint32_t planeCount;
  uint32_t planeCountAgain;
  uint32_t format;
  uint32_t matrix;
  uint8_t curve;
  uint8_t colors;
  uint32_t stride;
  uint16_t pixelSize;
  uint8_t elementWidth;
  uint8_t elementHeight;
  uint32_t offset;
  uint32_t width;
  uint32_t height;
  uint32_t size;
  uint64_t protection;
  uint32_t identifier;
  uint8_t components[kPlanes][8];
  uint64_t hasComponents;
  Plane planes[kPlanes];
  uint64_t hasPlanes;
  uint8_t compression[kPlanes][0x34];
  uint64_t hasCompression;
  uint32_t reserved0[2];
  uint8_t reserved1[47];
};
static_assert(offsetof(Surface, format) == 0xb);
static_assert(offsetof(Surface, stride) == 0x15);
static_assert(offsetof(Surface, identifier) == 0x35);
static_assert(sizeof(Surface) == 556);

// A408.
struct SubmitSwap {
  Swap swap;
  Surface surfaces[kSurfaces];
  uint64_t addresses[kSurfaces];
  uint64_t reserved0[kSurfaces];
  Surface moreSurfaces[kMoreSurfaces];
  uint64_t moreAddresses[kMoreSurfaces];
  uint8_t reserved1;
  uint64_t reserved2;
  uint64_t reserved3;
  uint8_t reserved4;
  uint32_t clear;
  uint32_t reserved5;
  uint8_t swapNull;
  uint8_t surfaceNull[kSurfaces];
  uint8_t moreSurfaceNull[kMoreSurfaces];
  uint8_t output1Null;
  uint8_t inputNull;
  uint8_t output2Null;
  uint8_t reserved6;
};
static_assert(offsetof(SubmitSwap, addresses) == 0xd18);
static_assert(offsetof(SubmitSwap, clear) == 0x186e);
static_assert(offsetof(SubmitSwap, surfaceNull) == 0x1877);
static_assert(offsetof(SubmitSwap, inputNull) == 0x1881);
static_assert(sizeof(SubmitSwap) == 6276);

struct SubmittedSwap {
  uint8_t output1;
  uint32_t output2;
  uint32_t failure;
  uint8_t reserved[3];
};
static_assert(sizeof(SubmittedSwap) == 12);

// A407, whose output begins the same way.
struct StartSwap {
  uint32_t identifier;
  uint8_t client[16];
  uint8_t identifierNull;
  uint8_t clientNull;
  uint8_t reserved[2];
};
struct StartedSwap {
  uint32_t identifier;
  uint8_t client[16];
  uint32_t failure;
};
static_assert((sizeof(StartSwap) == 24) && (sizeof(StartedSwap) == 24));

// A467.
struct AbortSwaps {
  uint8_t reserved0[13];
  uint8_t all;
  uint8_t reserved1[2];
  uint8_t clientNull;
  uint8_t reserved2[3];
};
static_assert(sizeof(AbortSwaps) == 20);
constexpr size_t kAbortSwapsOutput = 20;

// A412.
struct SetMode {
  uint32_t color;
  uint32_t timing;
};

// A472.
struct SetPower {
  uint64_t on;
  uint8_t reserved0;
  uint8_t outputNull;
  uint8_t reserved1[2];
};
struct PowerSet {
  uint32_t output;
  uint32_t failure;
};

// A441, a setting by number, of which only variable refresh is known: the slowest rate, in parts of
// 65536 of a Hz, or zero for none, and two values that are left zero. It counts from the next mode
// that is set.
constexpr uint32_t kVariableRefresh = 14;
constexpr uint32_t kVariableRefreshValues = 3;
struct SetParameter {
  uint32_t parameter;
  uint32_t values[8];
  uint32_t count;
};
static_assert(sizeof(SetParameter) == 40);

// A426.
struct GetColorRemap {
  uint32_t mode;
  uint8_t modeNull;
  uint8_t reserved[3];
};
constexpr size_t kGetColorRemapOutput = 8;

// D003.
struct Bandwidth {
  uint64_t reserved0;
  uint64_t scratch;
  uint64_t doorbell;
  uint32_t reserved1;
  uint32_t doorbellBit;
  uint32_t reserved2[7];
};
static_assert(sizeof(Bandwidth) == 60);

// D006: among the rest, how bright the panel becomes, in parts of 65536 of a cd/m², or zero.
struct FrameSync {
  uint32_t reserved0;
  uint32_t light;
  uint8_t reserved1[24];
};
static_assert(sizeof(FrameSync) == 32);

// D114.
struct TilingState {
  uint32_t value;
  uint32_t failure;
};

// D124: a number of the devicetree's, and what to take it as if it has none.
struct ReadNumber {
  char key[0x40];
  uint32_t count;
  uint32_t values[8];
};
struct NumberRead {
  uint32_t values[8];
  uint8_t found;
};
static_assert((sizeof(ReadNumber) == 100) && (sizeof(NumberRead) == 33));

// D127, a part of what D126 starts and D128 ends, which names it.
constexpr size_t kPartSize = 0x1000;
struct AttributesPart {
  uint8_t data[kPartSize];
  uint32_t offset;
  uint32_t length;
};
struct AttributesEnd {
  char key[0x40];
};

// D129.
struct AllocateBandwidth {
  uint64_t first;
  uint64_t second;
  uint8_t reserved[18];
};
struct BandwidthAllocated {
  uint64_t first;
  uint64_t second;
  uint32_t granted;
};
static_assert((sizeof(AllocateBandwidth) == 34) && (sizeof(BandwidthAllocated) == 20));

// D201.
struct MapForDma {
  uint64_t memory;
  uint8_t reserved[4];
};
struct MappedForDma {
  uint64_t reserved;
  uint64_t address;
  uint32_t failure;
};
static_assert((sizeof(MapForDma) == 12) && (sizeof(MappedForDma) == 20));

// D300.
struct Published {
  uint32_t property;
  uint32_t value;
};

// D401, D404 and D414: a number of an object's, both by name, the object's backward.
struct NamedNumber {
  char object[4];
  char key[0x40];
  uint64_t value;
  uint8_t valueNull;
  uint8_t reserved[3];
};
struct NumberFound {
  uint64_t value;
  uint8_t found;
  uint8_t reserved[3];
};
static_assert((sizeof(NamedNumber) == 80) && (sizeof(NumberFound) == 12));

// D411.
struct MapWindow {
  char object[4];
  uint32_t index;
  uint8_t reserved[8];
};
struct WindowMapped {
  uint64_t address;
  uint64_t physical;
  uint64_t size;
  uint32_t failure;
};
static_assert((sizeof(MapWindow) == 16) && (sizeof(WindowMapped) == 28));

// D451.
struct AllocateMemory {
  uint32_t reserved0;
  uint64_t size;
  uint8_t reserved1[8];
};
struct MemoryAllocated {
  uint64_t physical;
  uint64_t address;
  uint64_t size;
  uint32_t memory;
};
static_assert((sizeof(AllocateMemory) == 20) && (sizeof(MemoryAllocated) == 28));

// D452.
struct MapPhysical {
  uint64_t physical;
  uint64_t size;
  uint8_t reserved[8];
};
struct PhysicalMapped {
  uint64_t address;
  uint64_t size;
  uint32_t memory;
};
static_assert((sizeof(MapPhysical) == 24) && (sizeof(PhysicalMapped) == 20));
#pragma pack(pop)
} // namespace desktop::apple_dcp
