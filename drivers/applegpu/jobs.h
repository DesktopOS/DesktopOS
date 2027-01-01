/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What an Apple GPU's firmware runs
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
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
#include "firmware.h"

#include <cstddef>
#include <cstdint>

// The jobs the firmware of a Mac's GPU runs, and the queues they are in, as version 13.5 has them
// for an M1 Pro. See firmware.h for how these are written down.
namespace desktop::apple_gpu::firmware {
using Word [[gnu::aligned(1)]] = uint32_t;

// What an entry of a queue's ring leads to starts with what it is.
enum class Command : uint32_t {
  kRunVertex = 0,
  kRunFragment = 1,
  kRunCompute = 3,
  kBarrier = 4,
  kBindTilerBuffer = 6,
};

// A list of the firmware's, empty when it points at itself.
struct ListHead {
  Address prev;
  Address next;
};
static_assert(sizeof(ListHead) == 0x10);

// What has work that is not finished.
struct NotifierList {
  ListHead listHead;
  Long unknown10;
};
static_assert(sizeof(NotifierList) == 0x18);

struct NotifierState {
  uint32_t unknown14;
  Long unknown18;
  uint32_t unknown20;
  uint32_t vmSlot;
  uint32_t hasVertex;
  Long stampVertex[4];
  uint32_t hasFragment;
  Long stampFragment[4];
  uint32_t hasCompute;
  Long stampCompute[4];
  uint32_t inList;
  ListHead listHead;
  uint8_t unknownBuffer[0x8];
};
static_assert(sizeof(NotifierState) == 0x9c);

// How many of a queue's jobs the firmware has to finish before it says so: `threshold` is where
// the driver keeps the count of those it has started.
struct Notifier {
  Address threshold;
  uint32_t generation;
  uint32_t currentCount;
  uint32_t unknown10;
  NotifierState state;
};
static_assert(sizeof(Notifier) == 0xb0);

// Has a queue wait until another's stamp has reached a value.
struct Barrier {
  Command tag;
  Address waitStamp;
  uint32_t waitValue;
  uint32_t waitSlot;
  uint32_t stampSelf;
  uint32_t number;
  uint32_t externalBarrier;
  uint32_t internalBarrierType;
  uint8_t reserved0[0x1c];
};
static_assert(sizeof(Barrier) == 0x40);

// What the firmware keeps of a client. Its first bytes are made as `fresh` gives them.
struct GpuContext {
  uint8_t unknown0;
  uint8_t unknown1;
  uint8_t unknown2[0x2];
  uint8_t unknown4;
  uint8_t unknown5;
  uint8_t unknown6[0x18];
  uint8_t unknown1E;
  uint8_t unknown1F;
  uint8_t unknown20[0x3];
  uint8_t unknown23;
  uint8_t unknown24[0x1c];
};
static_assert(sizeof(GpuContext) == 0x40);

// Where each side is in a queue's ring, which holds the addresses of jobs.
struct QueueRing {
  uint32_t gpuDoneAt;
  uint8_t reserved0[0xc];
  uint32_t unknown10;
  uint8_t reserved1[0xc];
  uint32_t unknown20;
  uint8_t reserved2[0xc];
  uint32_t gpuReadAt;
  uint8_t reserved3[0xc];
  uint32_t cpuWriteAt;
  uint8_t reserved4[0xc];
  uint32_t ringSize;
  uint8_t reserved5[0xc];
  uint32_t cpuFreeAt;
  uint8_t reserved6[0xc];
};
static_assert(sizeof(QueueRing) == 0x70);

// How the firmware schedules a queue, by its priority from the highest.
struct Priority {
  uint32_t f0;
  uint32_t f1;
  Long f2;
  uint32_t f3;
  uint32_t f4;
  uint32_t f5;
};
static_assert(sizeof(Priority) == 0x1c);

// A queue: the jobs of one kind that run one after the other.
struct QueueInfo {
  Address state;
  Address ring;
  Address notifierList;
  Address gpuBuffer;
  uint32_t gpuReadAt1;
  uint32_t gpuReadAt2;
  uint32_t gpuReadAt3;
  int32_t eventId;
  Priority priority;
  int32_t unknown4C;
  uint32_t number;
  int32_t unknown54;
  Long unknown58;
  uint32_t busy;
  uint8_t reserved0[0x20];
  uint32_t unknown84_0;
  uint32_t unknown84State;
  uint32_t errorCount;
  uint32_t unknown8C;
  uint32_t unknown90;
  uint32_t unknown94;
  uint32_t pending;
  uint32_t unknown9C;
  Address gpuContext;
  Long unknownA8;
  uint32_t unknownB0;
};
static_assert(sizeof(QueueInfo) == 0xb8);

// What finishes with a job: the stamp the GPU writes, and the firmware's copy of it.
struct JobMeta {
  uint16_t unknown0;
  uint8_t unknown2;
  uint8_t noPreemption;
  Address stamp;
  Address firmwareStamp;
  uint32_t stampValue;
  uint32_t stampSlot;
  uint32_t notifierIndex;
  uint32_t flushStamps;
  uint32_t number;
  uint32_t eventSequence;
};
static_assert(sizeof(JobMeta) == 0x2c);

struct EncoderParameters {
  uint32_t unknown8;
  uint32_t syncGrow;
  uint32_t unknown10;
  uint32_t encoderId;
  uint32_t unknown18;
  uint32_t unknownMask;
  Long samplerArray;
  uint32_t samplerCount;
  uint32_t samplerMax;
};
static_assert(sizeof(EncoderParameters) == 0x28);

// When a job started and ended, in ticks of the timer.
struct JobTimestamps {
  uint64_t start;
  uint64_t end;
};
static_assert(sizeof(JobTimestamps) == 0x10);

struct RenderTimestamps {
  JobTimestamps vertex;
  JobTimestamps fragment;
};
static_assert(sizeof(RenderTimestamps) == 0x20);

// Where times go.
struct TimestampPointers {
  Address startAddress;
  Address endAddress;
};
static_assert(sizeof(TimestampPointers) == 0x10);

// The tiler writes what it makes of a scene's geometry into a buffer of pages, 32 KB each, which
// come in blocks of four and which the scenes of a queue share. It grows between scenes.
struct TilerBlocks {
  uint32_t total;
  uint32_t writeAt;
  uint32_t unknown;
  uint8_t reserved0[0x34];
};
static_assert(sizeof(TilerBlocks) == 0x40);

struct TilerCounter {
  uint32_t count;
  uint8_t reserved0[0x3c];
};
static_assert(sizeof(TilerCounter) == 0x40);

struct TilerStatistics {
  uint32_t maxPages;
  uint32_t maxB;
  uint32_t overflowCount;
  uint32_t gpuC;
  uint8_t reserved0[0x10];
  uint32_t reset;
  uint8_t reserved1[0x1c];
};
static_assert(sizeof(TilerStatistics) == 0x40);

struct TilerBuffer {
  uint32_t gpuCounter;
  uint32_t unknown4;
  int32_t lastId;
  int32_t currentId;
  uint32_t unknown10;
  uint32_t gpuCounter2;
  uint32_t unknown18;
  Address pageList;
  uint32_t pageListSize;
  uint32_t pageCount;
  uint32_t maxBlocks;
  uint32_t blockCount;
  uint32_t unknown38;
  Address blockList;
  Address blockControl;
  uint32_t lastPage;
  uint32_t gpuPagePtr1;
  uint32_t gpuPagePtr2;
  uint32_t unknown58;
  uint32_t blockSize;
  Long unknown60;
  Address counter;
  uint32_t unknown70;
  uint32_t unknown74;
  uint32_t unknown78;
  uint32_t unknown7C;
  uint32_t unknown80;
  uint32_t maxPages;
  uint32_t maxPagesInMemory;
  uint32_t unknown8C;
  uint8_t unknown90[0x30];
};
static_assert(sizeof(TilerBuffer) == 0xbc);

// One scene, from its geometry to its pixels.
struct Scene {
  uint32_t passPageCount;
  uint32_t unknown4;
  Long unknown8;
  Long unknown10;
  Address userBuffer;
  uint32_t unknown20;
  Long unknown28;
  Address statistics;
  uint32_t totalPageCount;
  Long unknown30;
  Long unknown38;
};
static_assert(sizeof(Scene) == 0x48);

// Gives the firmware a tiler buffer it does not have in the slot, or that has grown.
struct BindTilerBuffer {
  Command tag;
  uint32_t vmSlot;
  uint32_t bufferSlot;
  uint32_t unknownC;
  uint32_t blockCount;
  Address buffer;
  uint32_t stampValue;
};
static_assert(sizeof(BindTilerBuffer) == 0x20);

struct TilingParameters {
  uint32_t regionSize;
  uint32_t unknown4;
  uint32_t primitiveControl;
  uint16_t xMax;
  uint16_t yMax;
  uint32_t screen;
  uint32_t mtile1;
  uint32_t mtile2;
  uint32_t tilesPerMtile;
  uint32_t parameterTableStride;
  uint32_t unknown24;
  uint32_t unknown28;
  uint32_t helperConfiguration;
  uint8_t reserved0[0x70];
};
static_assert(sizeof(TilingParameters) == 0xa0);

struct VertexParameters1 {
  Long unknown0;
  float unknown8;
  float unknownC;
  Address tilerTilemap;
  Address clusterTilemaps;
  Address parameterTable;
  Address tilerHeap;
  Long iogpuUnknown54;
  Long iogpuUnknown56;
  Address cluster1;
  uint32_t utileConfig;
  uint32_t unknown4C;
  Long multisampleControl;
  Address tilerLayers;
  Address clusterLayers;
  uint32_t coreMask[2];
  Address preempt1;
  Address preempt2;
  Long unknown80;
  Address preempt3;
  Long controlStreamBase;
  Address cluster2;
  Address cluster3;
  uint32_t tilingControl;
  uint32_t unknownAC;
  Long unknownB0[6];
  Long shaderBase;
  Address cluster4;
  Long unknownF0;
  Long unknownF8;
  uint32_t helperProgram;
  uint32_t unknown104;
  Long helperArgument;
  Long unknown110;
  uint32_t unknown118;
  uint8_t reserved0[0x268];
};
static_assert(sizeof(VertexParameters1) == 0x384);

struct VertexParameters2 {
  uint32_t unknown480[4];
  Long unknown498;
  uint32_t unknown4A0;
  Address preempt1;
  uint32_t unknown4AC;
  Long unknown4B0;
  uint32_t unknown4B8;
  Long unknown4BC;
  uint8_t unknown4c4Padding[0x48];
  uint32_t unknown50C;
  Long unknown510;
  Long unknown518;
  Long unknown520;
};
static_assert(sizeof(VertexParameters2) == 0xa0);

// The half of a scene that makes its geometry into tiles.
struct RunVertex {
  Command tag;
  Long counter;
  uint32_t vmSlot;
  uint32_t unknown8;
  Address notifier;
  uint32_t bufferSlot;
  uint32_t unknown1C;
  Address buffer;
  Address scene;
  Address tilerMemory;
  uint32_t unknown34;
  VertexParameters1 jobParameters1;
  TilingParameters tiling;
  Address parameterTable;
  Long parameterTableSize;
  Address microsequence;
  uint32_t microsequenceSize;
  uint32_t fragmentStampSlot;
  uint32_t fragmentStampValue;
  uint32_t unknownPointee;
  uint32_t unknownPad;
  VertexParameters2 jobParameters2;
  EncoderParameters encoder;
  uint32_t unknown55C;
  uint32_t unknown560;
  uint32_t syncGrow;
  uint32_t unknown568;
  uint32_t usesScratch;
  JobMeta meta;
  uint32_t unknownAfterMeta;
  Long unknownBuffer0;
  Long unknownBuffer8;
  Long unknownBuffer10;
  Long commandTime;
  TimestampPointers timestampPointers;
  TimestampPointers userTimestampPointers;
  uint8_t clientSequence;
  uint8_t reserved0[3];
  uint32_t unknown5D8;
  uint8_t unknown5DC;
  Long unknownTime;
  uint8_t unknown5DD_8[0x1b];
};
static_assert(sizeof(RunVertex) == 0x608);

struct BackgroundProgram {
  Long resources;
  Long address;
};
static_assert(sizeof(BackgroundProgram) == 0x10);

struct EndOfTileProgram {
  Long unknown0;
  uint32_t unknown8;
  uint32_t resources;
  uint32_t unknown10;
  uint32_t address;
  uint32_t unknown18;
  uint32_t unknown1cPadding;
};
static_assert(sizeof(EndOfTileProgram) == 0x20);

struct PaddedAddress {
  Long pointer;
  Long unknownPadding;
};
static_assert(sizeof(PaddedAddress) == 0x10);

struct Framebuffer {
  uint32_t ispControl;
  uint32_t unknown2;
  uint32_t width;
  uint32_t height;
  Long unknown3;
};
static_assert(sizeof(Framebuffer) == 0x18);

struct FragmentParameters1 {
  uint32_t utileConfig;
  uint32_t unknown4;
  BackgroundProgram background;
  Long multisampleControl;
  Long ispScissorBase;
  Long ispDbiasBase;
  Framebuffer framebuffer;
  Long zlsPixels;
  Long ispQueryBase;
  Long zlsControl;
  Long zLoad;
  Long zStore;
  Long sLoad;
  Long sStore;
  Long zLoadStride;
  Long zStoreStride;
  Long sLoadStride;
  Long sStoreStride;
  Long zLoadCompressed;
  Long zLoadCompressedStride;
  Long zStoreCompressed;
  Long zStoreCompressedStride;
  Long sLoadCompressed;
  Long sLoadCompressedStride;
  Long sStoreCompressed;
  Long sStoreCompressedStride;
  Address tilerTilemap;
  Address tilerLayers;
  Long mtileStrideDwords;
  Address tilerHeap;
  Long tileConfig;
  Address framebufferMemory;
  Long unknown108[0x6];
  Long shaderBase;
  Long unknown140;
  uint32_t helperProgram;
  uint32_t unknown14C;
  Long helperArgument;
  Long unknown158;
  Long unknown160;
  uint8_t reserved0[0x1d8];
};
static_assert(sizeof(FragmentParameters1) == 0x348);

struct FragmentParameters2 {
  uint32_t endOfTileResources;
  uint32_t endOfTileAddress;
  uint32_t unknown8;
  uint32_t unknownC;
  float ispMergeUpperX;
  float ispMergeUpperY;
  Long unknown18;
  uint16_t utilesPerMtileY;
  uint16_t utilesPerMtileX;
  uint32_t unknown24;
  uint32_t tileCounts;
  uint32_t blocksPerUtile;
  uint32_t backgroundDepth;
  uint32_t backgroundValues;
  uint32_t unknown38;
  uint32_t unknown3C;
  uint32_t helperConfiguration;
  uint8_t reserved0[0xac];
};
static_assert(sizeof(FragmentParameters2) == 0xf0);

struct FragmentParameters3 {
  PaddedAddress ispDbiasBase;
  PaddedAddress ispScissorBase;
  Long ispQueryBase;
  Long unknown118;
  Long unknown120[0x25];
  BackgroundProgram unknownPartialBackground;
  Long unknown258;
  Long unknown260;
  Long unknown268;
  Long unknown270;
  BackgroundProgram partialBackground;
  Long zlsControl;
  Long unknown290;
  Long zLoad;
  Long zPartialStride;
  Long zPartialCompressedStride;
  Long zStore;
  Long zPartial;
  Long zPartialCompressed;
  Long sLoad;
  Long sPartialStride;
  Long sPartialCompressedStride;
  Long sStore;
  Long sPartial;
  Long sPartialCompressed;
  Long unknown2F8[2];
  uint32_t blocksPerUtile;
  uint32_t unknown30C;
  Framebuffer framebuffer;
  Long tileConfig;
  uint8_t unknown328Padding[0x8];
  EndOfTileProgram unknownPartialEndOfTile;
  EndOfTileProgram partialEndOfTile;
  uint32_t backgroundDepth;
  uint32_t backgroundValues;
  uint32_t sampleSize;
  uint32_t unknown37C;
  Long unknown380;
  Long unknown388;
  Long unknown390_0;
  Long zlsPixels;
};
static_assert(sizeof(FragmentParameters3) == 0x2b8);

// The half that makes tiles into pixels.
struct RunFragment {
  Command tag;
  Long counter;
  uint32_t vmSlot;
  uint32_t unknown8;
  Address microsequence;
  uint32_t microsequenceSize;
  Address notifier;
  Address buffer;
  Address scene;
  Address tilerMemory;
  Address tilerTilemap;
  Long multisampleControl;
  uint32_t samples;
  uint16_t tilesPerMtileY;
  uint16_t tilesPerMtileX;
  Long unknown50;
  Long unknown58;
  float ispMergeUpperX;
  float ispMergeUpperY;
  Long unknown68;
  Long tileCount;
  FragmentParameters1 jobParameters1;
  FragmentParameters2 jobParameters2;
  FragmentParameters3 jobParameters3;
  uint32_t unknown758Flag;
  uint32_t unknown75cFlag;
  uint8_t unknownBuffer[0x110];
  uint32_t busyFlag;
  uint32_t tilerOverflowCount;
  uint32_t unknown878;
  EncoderParameters encoder;
  uint32_t processEmptyTiles;
  uint32_t noClearPipelineTextures;
  uint32_t msaaZs;
  uint32_t unknownPointee;
  uint32_t unknownV133;
  JobMeta meta;
  uint32_t unknownAfterMeta;
  Long unknownBuffer0;
  Long unknownBuffer8;
  Long unknownBuffer10;
  Long commandTime;
  TimestampPointers timestampPointers;
  TimestampPointers userTimestampPointers;
  uint8_t clientSequence;
  uint8_t reserved0[3];
  uint32_t unknown928;
  uint8_t unknown92C;
  Long unknownTime;
  uint8_t unknown92D_8[0x1b];
};
static_assert(sizeof(RunFragment) == 0x96c);

struct ComputeParameters1 {
  Address preempt1;
  Long controlStreamBase;
  Address preempt2;
  Address preempt3;
  Address preempt4;
  Address preempt5;
  Long shaderBase;
  Long unknown38;
  uint32_t helperProgram;
  uint32_t unknown44;
  Long helperArgument;
  uint32_t helperConfiguration;
  uint32_t unknown54;
  uint32_t unknown58;
  uint32_t unknown5C;
  uint32_t iogpuUnknown40;
  uint8_t reserved0[0xfc];
};
static_assert(sizeof(ComputeParameters1) == 0x160);

struct ComputeParameters2 {
  uint32_t unknown0_0;
  uint8_t unknown0[0x24];
  Address preempt1;
  Long controlStreamEnd;
  uint8_t unknown34[0x20];
  uint32_t unknownG14x;
  uint32_t unknown58;
};
static_assert(sizeof(ComputeParameters2) == 0x60);

// A dispatch.
struct RunCompute {
  Command tag;
  Long counter;
  uint32_t unknown4;
  uint32_t vmSlot;
  Address notifier;
  uint32_t unknownPointee;
  uint8_t reserved0[0x50];
  ComputeParameters1 jobParameters1;
  uint8_t reserved1[0x20];
  Address microsequence;
  uint32_t microsequenceSize;
  ComputeParameters2 jobParameters2;
  EncoderParameters encoder;
  JobMeta meta;
  Long commandTime;
  TimestampPointers timestampPointers;
  TimestampPointers userTimestampPointers;
  uint8_t clientSequence;
  uint8_t reserved2[3];
  uint32_t unknown2D4;
  uint8_t unknown2D8;
  Long contextStoreRequest;
  Long contextStoreDone;
  uint8_t unknown2E9[0x14];
  Word unknownFlag;
  uint8_t unknownPad[0x10];
};
static_assert(sizeof(RunCompute) == 0x31c);

// Memory the GPU writes as it draws, whose cache lines the firmware cleans.
struct Attachment {
  Long address;
  uint32_t size;
  uint16_t unknownC;
  uint16_t unknownE;
};
static_assert(sizeof(Attachment) == 0x10);

struct Attachments {
  Attachment list[16];
  uint32_t count;
};
static_assert(sizeof(Attachments) == 0x104);

// The steps the firmware takes to run a job.
//
// Writes down the time.
struct TakeTime {
  uint32_t header;
  Address commandTime;
  Address timePointers;
  Address updateTime;
  Address workQueue;
  Address userTimePointers;
  Address unknownTime;
  uint32_t number;
  uint32_t unknown30Padding;
};
static_assert(sizeof(TakeTime) == 0x3c);

struct StartVertex {
  uint32_t header;
  Address tiling;
  Address jobParameters1;
  Address buffer;
  Address scene;
  Address statistics;
  Address workQueue;
  uint32_t vmSlot;
  uint32_t unknown38;
  uint32_t eventGeneration;
  uint32_t bufferSlot;
  uint32_t unknown44;
  Long eventSequence;
  uint32_t unknown50;
  Address unknownPointer;
  Address unknownJobBuffer;
  uint32_t unknown64;
  uint32_t unknown68;
  uint32_t number;
  Attachments attachments;
  uint32_t reserved0;
  Long counter;
  Address notifierBuffer;
  uint32_t unknown178;
};
static_assert(sizeof(StartVertex) == 0x18c);

struct FinalizeVertex {
  uint32_t header;
  Address scene;
  Address buffer;
  Address statistics;
  Address workQueue;
  uint32_t vmSlot;
  uint32_t unknown28;
  Address unknownPointer;
  uint32_t unknown34;
  uint32_t number;
  Address firmwareStamp;
  uint32_t stampValue;
  Long unknown48;
  uint32_t unknown50;
  uint32_t unknown54;
  Long unknown58;
  uint32_t unknown60;
  uint32_t unknown64;
  uint32_t unknown68;
  int32_t restartBranchOffset;
  uint32_t hasAttachments;
  uint8_t unknown74[0x10];
};
static_assert(sizeof(FinalizeVertex) == 0x84);

struct StartFragment {
  uint32_t header;
  Address jobParameters2;
  Address jobParameters1;
  Address scene;
  Address statistics;
  Address busyFlag;
  Address tilerOverflowCount;
  Address unknownPointer;
  Address workQueue;
  Address workItem;
  uint32_t vmSlot;
  uint32_t unknown50;
  uint32_t eventGeneration;
  uint32_t bufferSlot;
  uint32_t syncGrow;
  Long eventSequence;
  uint32_t unknown68;
  Address unknown758Flag;
  Address unknownJobBuffer;
  Long unknown7C_0;
  uint32_t unknown7C;
  uint32_t unknown80;
  uint32_t unknown84;
  uint32_t number;
  Attachments attachments;
  uint32_t reserved0;
  Long counter;
  Address notifierBuffer;
};
static_assert(sizeof(StartFragment) == 0x1ac);

struct FinalizeFragment {
  uint32_t header;
  uint32_t number;
  uint32_t unknown8;
  Address firmwareStamp;
  uint32_t stampValue;
  uint32_t unknown18;
  Address scene;
  Address buffer;
  Long unknown2C;
  Address statistics;
  Address unknownPointer;
  Address busyFlag;
  Address workQueue;
  Address workItem;
  uint32_t vmSlot;
  uint32_t unknown60;
  Address unknown758Flag;
  Long unknown6C_0;
  Long unknown6C;
  Long unknown74;
  Long unknown7C;
  Long unknown84;
  Long unknown8C;
  int32_t restartBranchOffset;
  uint32_t hasAttachments;
  uint8_t unknown9C[0x10];
};
static_assert(sizeof(FinalizeFragment) == 0xb4);

struct StartCompute {
  uint32_t header;
  Address unknownPointer;
  Address jobParameters1;
  Address statistics;
  Address workQueue;
  uint32_t vmSlot;
  uint32_t unknown28;
  uint32_t eventGeneration;
  Long eventSequence;
  uint32_t unknown38;
  Address jobParameters2;
  uint32_t unknown44;
  uint32_t number;
  Attachments attachments;
  uint32_t reserved0;
  Address unknownFlag;
  Long counter;
  Address notifierBuffer;
};
static_assert(sizeof(StartCompute) == 0x16c);

struct FinalizeCompute {
  uint32_t header;
  Address statistics;
  Address workQueue;
  uint32_t vmSlot;
  Address jobParameters2;
  uint32_t unknown24;
  uint32_t number;
  Address firmwareStamp;
  uint32_t stampValue;
  uint32_t unknown38;
  uint32_t unknown3C;
  uint32_t unknown40;
  uint32_t unknown44;
  uint32_t unknown48;
  uint32_t unknown4C;
  uint32_t unknown50;
  uint32_t unknown54;
  uint32_t unknown58;
  int32_t restartBranchOffset;
  uint32_t hasAttachments;
  uint8_t unknown64[0xd];
  Address unknownFlag;
  uint8_t unknown79[0x7];
};
static_assert(sizeof(FinalizeCompute) == 0x7c);

// A job's steps are in a row, each starting with what it is.
namespace step {
constexpr uint32_t kWaitForVertex = 0x01 | (1u << 8);
constexpr uint32_t kWaitForFragment = 0x01 | (1u << 16);
constexpr uint32_t kWaitForCompute = 0x01 | (1u << 23);
constexpr uint32_t kRetire = 0x18 | 0x40000000;
constexpr uint32_t kTakeEndTime = 0x19;
constexpr uint32_t kTakeStartTime = 0x19 | (1u << 31);
constexpr uint32_t kStartVertex = 0x22;
constexpr uint32_t kFinalizeVertex = 0x23;
constexpr uint32_t kStartFragment = 0x24;
constexpr uint32_t kFinalizeFragment = 0x25;
constexpr uint32_t kStartCompute = 0x29;
constexpr uint32_t kFinalizeCompute = 0x2a;
} // namespace step

constexpr Priority kPriorityOf[kPriorities] = {
    {0, 0, 0xffffffffffff0000, 1, 0, 1},
    {1, 1, 0xffffffff00000000, 0, 0, 0},
    {2, 2, 0xffff000000000000, 0, 0, 2},
    {3, 3, 0, 0, 0, 3},
};
} // namespace desktop::apple_gpu::firmware
