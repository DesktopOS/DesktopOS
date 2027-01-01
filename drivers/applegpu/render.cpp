/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Scenes an Apple GPU draws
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
#include "gpu.h"
#include "submitting.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <utility>

namespace desktop::apple_gpu {
namespace {
constexpr uint32_t kTilingControl = 0xa540;
constexpr uint32_t kOneCluster = 1u << 0;

constexpr uint32_t kLargestSide = 16384;
constexpr uint32_t kMostLayers = 2048;

constexpr uint32_t divided(uint32_t value, uint32_t by) { return (value + by - 1) / by; }
constexpr uint32_t aligned(uint32_t value, uint32_t to) { return divided(value, to) * to; }
} // namespace

// How a scene is cut up, or nothing for one the GPU cannot draw.
std::optional<Tiling> Queue::tile(const drm_asahi_cmd_render &render, uint32_t clusters) {
  uint32_t width = render.width_px;
  uint32_t height = render.height_px;
  uint32_t layers = render.layers;
  uint32_t utileWidth = render.utile_width_px;
  uint32_t utileHeight = render.utile_height_px;
  if (!width || !height || (width > kLargestSide) || (height > kLargestSide) || !layers ||
      (layers > kMostLayers) || ((utileWidth != 32) && (utileWidth != 16)) ||
      ((utileHeight != 32) && (utileHeight != 16)) || (utileHeight > utileWidth) ||
      ((render.samples != 1) && (render.samples != 2) && (render.samples != 4))) {
    return std::nullopt;
  }

  // A tile is cut into the pieces a core draws at once, and tiles are kept in sixteen parts.
  constexpr uint32_t kTile = 32;
  constexpr uint32_t kParts = 4;
  constexpr uint32_t kRegionEntry = 5;
  constexpr uint32_t kParameterEntry = 8;
  Tiling tiling;
  auto across = kTile / utileWidth;
  auto down = kTile / utileHeight;
  auto utiles = across * down;
  tiling.utileWidth = utileWidth;
  tiling.utileHeight = utileHeight;
  tiling.tilesX = divided(width, kTile);
  tiling.tilesY = divided(height, kTile);
  tiling.tilesPerMtileX = aligned(divided(tiling.tilesX, kParts), 4);
  tiling.tilesPerMtileY = aligned(divided(tiling.tilesY, kParts), 4);
  tiling.utilesPerMtileX = tiling.tilesPerMtileX * across;
  tiling.utilesPerMtileY = tiling.tilesPerMtileY * down;
  auto perPart = tiling.tilesPerMtileX * tiling.tilesPerMtileY;
  auto regionSize = aligned(kRegionEntry * perPart * utiles, 4) / 4;
  auto parameterStride = kParameterEntry * utiles * perPart / 4;
  constexpr size_t kAllParts = sizeof(uint32_t) * kParts * kParts;
  tiling.tilemapSize = kAllParts * regionSize * layers;
  tiling.parameterTableSize = kAllParts * parameterStride * layers * clusters;
  if (clusters > 1) {
    constexpr uint32_t kTilesPerBlock = 0x1980;
    tiling.clusterStride =
        divided(aligned(tiling.tilesX, 2) * aligned(tiling.tilesY, 4) * utiles, kTilesPerBlock);
    tiling.clusterBlocks = tiling.clusterStride * layers;
  }
  tiling.layersSize = (layers > 1) ? 0x100 : 0;
  constexpr uint32_t kTilesInBlock = 128;
  tiling.blocks = aligned(divided(tiling.tilesX * tiling.tilesY, kTilesInBlock), 8);
  if (clusters > 1) {
    tiling.blocks = std::max<size_t>(tiling.blocks, 7 + 2 * layers);
  }

  auto thirds = [](uint32_t part) { return 3 * part | ((2 * part) << 9) | (part << 18); };
  tiling.parameters = {.regionSize = regionSize,
                       .unknown4 = 0x88,
                       .primitiveControl = render.ppp_ctrl,
                       .xMax = static_cast<uint16_t>(width - 1),
                       .yMax = static_cast<uint16_t>(height - 1),
                       .screen = ((tiling.tilesY - 1) << 12) | (tiling.tilesX - 1),
                       .mtile1 = thirds(tiling.tilesPerMtileX),
                       .mtile2 = thirds(tiling.tilesPerMtileY),
                       .tilesPerMtile = perPart,
                       .parameterTableStride = parameterStride,
                       .unknown24 = 0x100,
                       .unknown28 = (layers > 1) ? (0xe000 | (layers - 1)) : 0x8000,
                       .helperConfiguration = render.vertex_helper.cfg,
                       .reserved0 = {}};
  return tiling;
}

void Queue::render(const drm_asahi_cmd_render &render, Submitting &submitting, bool last) {
  using namespace firmware;
  auto &vertex = *submitting.vertex;
  auto &fragment = *submitting.fragment;
  auto &heaps = gpu_.heaps();
  auto clustered =
      (gpu_.identity().clusters > 1) && !(render.flags & DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING);
  auto tiling = *tile(render, clustered ? gpu_.identity().clusters : 1);
  auto slot = submitting.submission->space->slot();

  auto grew = tiler_.fit();
  grew = tiler_.grow(tiling.blocks) || grew;
  auto scene = std::make_shared<apple_gpu::Scene>(gpu_, tiler_, space_->gpuHeap(), tiling);

  Times vertexTimes(render.ts_vtx, submitting.times);
  Times fragmentTimes(render.ts_frag, submitting.times);
  auto times = std::make_shared<Block>(heaps.shared.allocate(sizeof(RenderTimestamps)));

  auto notifierBuffer = notifier_.address() + offsetof(Notifier, state.unknownBuffer);
  auto fragmentCount = counter_;
  auto vertexCount = counter_ + 1;
  counter_ += 2;

  auto vertexPoint = vertex.next();
  auto fragmentPoint = fragment.next();
  auto utileConfiguration = ((tiling.utileWidth / 16) << 12) | ((tiling.utileHeight / 16) << 14) |
                            static_cast<uint32_t>(std::countr_zero(render.samples));
  auto encoder = encoderParameters(render.sampler_heap, render.sampler_count);

  // The fragments wait for the vertices of the same scene.
  wait(gpu_, fragment, vertexPoint, true);

  {
    auto block = heaps.gpuRead.allocate(sizeof(RunFragment));
    auto &job = block.as<RunFragment>();
    auto at = [&](size_t offset) { return block.address() + offset; };
    auto statistics = gpu_.statistics(Pipe::kFragment);

    uint64_t tileConfiguration = 0x280;
    tileConfiguration |= (render.layers > 1) ? 1 : 0;
    tileConfiguration |= (render.flags & DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES) ? 0x10000 : 0;
    constexpr uint32_t kTileMemoryBlock = 2048;
    auto blocksPerUtile = divided(uint32_t{render.sample_size_B} * render.samples *
                                      tiling.utileWidth * tiling.utileHeight,
                                  kTileMemoryBlock);
    Framebuffer framebuffer{.ispControl = 0xc000 | (render.flags & DRM_ASAHI_RENDER_DBIAS_IS_INT),
                            .unknown2 = 0,
                            .width = render.width_px,
                            .height = render.height_px,
                            .unknown3 = 0x100000};
    auto framebufferMemory = space_->gpuHeap().allocate(0x8000);
    BackgroundProgram partialBackground{.resources = render.partial_bg.rsrc_spec,
                                        .address = render.partial_bg.usc};
    EndOfTileProgram partialEnd{.unknown0 = 0,
                                .unknown8 = 0,
                                .resources = render.partial_eot.rsrc_spec,
                                .unknown10 = 0,
                                .address = render.partial_eot.usc,
                                .unknown18 = 0,
                                .unknown1cPadding = 0};
    auto mergeX = std::bit_cast<float>(render.isp_merge_upper_x);
    auto mergeY = std::bit_cast<float>(render.isp_merge_upper_y);

    job.tag = Command::kRunFragment;
    job.counter = fragmentCount;
    job.vmSlot = slot;
    job.notifier = notifier_.address();
    job.buffer = scene->buffer();
    job.scene = scene->address();
    job.tilerMemory = scene->kernelBuffer();
    job.tilerTilemap = scene->tilemap();
    job.multisampleControl = render.ppp_multisamplectl;
    job.samples = render.samples;
    job.tilesPerMtileY = static_cast<uint16_t>(tiling.tilesPerMtileY);
    job.tilesPerMtileX = static_cast<uint16_t>(tiling.tilesPerMtileX);
    job.ispMergeUpperX = mergeX;
    job.ispMergeUpperY = mergeY;
    job.tileCount = uint64_t{tiling.tilesX} * tiling.tilesY;

    auto &first = job.jobParameters1;
    first.utileConfig = utileConfiguration;
    first.background = {.resources = render.bg.rsrc_spec, .address = render.bg.usc};
    first.multisampleControl = render.ppp_multisamplectl;
    first.ispScissorBase = render.isp_scissor_base;
    first.ispDbiasBase = render.isp_dbias_base;
    first.framebuffer = framebuffer;
    first.zlsPixels = render.isp_zls_pixels;
    first.ispQueryBase = render.isp_oclqry_base;
    first.zlsControl = render.zls_ctrl;
    first.zLoad = first.zStore = render.depth.base;
    first.sLoad = first.sStore = render.stencil.base;
    first.zLoadStride = first.zStoreStride = render.depth.stride;
    first.sLoadStride = first.sStoreStride = render.stencil.stride;
    first.zLoadCompressed = first.zStoreCompressed = render.depth.comp_base;
    first.zLoadCompressedStride = first.zStoreCompressedStride = render.depth.comp_stride;
    first.sLoadCompressed = first.sStoreCompressed = render.stencil.comp_base;
    first.sLoadCompressedStride = first.sStoreCompressedStride = render.stencil.comp_stride;
    first.tilerTilemap = scene->tilemap();
    first.tilerLayers = scene->layers();
    first.mtileStrideDwords = (4 * uint64_t{tiling.parameters.regionSize}) << 24;
    first.tilerHeap = scene->heap();
    first.tileConfig = tileConfiguration;
    first.framebufferMemory = framebufferMemory.address();
    first.shaderBase = shaders_;
    first.unknown140 = 0x8c60;
    first.helperProgram = render.fragment_helper.binary;
    first.helperArgument = render.fragment_helper.data;
    first.unknown158 = 0x1c;

    auto &second = job.jobParameters2;
    second.endOfTileResources = render.eot.rsrc_spec;
    second.endOfTileAddress = render.eot.usc;
    second.ispMergeUpperX = mergeX;
    second.ispMergeUpperY = mergeY;
    second.utilesPerMtileY = static_cast<uint16_t>(tiling.utilesPerMtileY);
    second.utilesPerMtileX = static_cast<uint16_t>(tiling.utilesPerMtileX);
    second.tileCounts = tiling.parameters.screen;
    second.blocksPerUtile = blocksPerUtile;
    second.backgroundDepth = render.isp_bgobjdepth;
    second.backgroundValues = render.isp_bgobjvals | 0x400;
    second.unknown3C = 1;
    second.helperConfiguration = render.fragment_helper.cfg;

    // For when the buffer is full and the tiles so far are drawn to have it back.
    auto &third = job.jobParameters3;
    third.ispDbiasBase.pointer = render.isp_dbias_base;
    third.ispScissorBase.pointer = render.isp_scissor_base;
    third.ispQueryBase = render.isp_oclqry_base;
    third.unknownPartialBackground = partialBackground;
    third.partialBackground = partialBackground;
    third.zlsControl = render.zls_ctrl;
    third.zLoad = third.zStore = third.zPartial = render.depth.base;
    third.zPartialStride = render.depth.stride;
    third.zPartialCompressed = render.depth.comp_base;
    third.zPartialCompressedStride = render.depth.comp_stride;
    third.sLoad = third.sStore = third.sPartial = render.stencil.base;
    third.sPartialStride = render.stencil.stride;
    third.sPartialCompressed = render.stencil.comp_base;
    third.sPartialCompressedStride = render.stencil.comp_stride;
    third.blocksPerUtile = blocksPerUtile;
    third.framebuffer = framebuffer;
    third.tileConfig = tileConfiguration;
    third.unknownPartialEndOfTile = partialEnd;
    third.partialEndOfTile = partialEnd;
    third.backgroundDepth = render.isp_bgobjdepth;
    third.backgroundValues = render.isp_bgobjvals;
    third.sampleSize = render.sample_size_B;
    third.zlsPixels = render.isp_zls_pixels;

    job.encoder = encoder;
    job.processEmptyTiles = (render.flags & DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES) ? 1 : 0;
    job.noClearPipelineTextures = 1;
    job.meta = jobMeta(fragment, last);
    job.unknownBuffer10 = 1;
    job.timestampPointers = {
        .startAddress = times->address() + offsetof(RenderTimestamps, fragment.start),
        .endAddress = times->address() + offsetof(RenderTimestamps, fragment.end)};
    job.userTimestampPointers = fragmentTimes.addresses;
    job.clientSequence = static_cast<uint8_t>(number_);

    Steps steps;
    StartFragment start{};
    start.header = step::kStartFragment;
    start.jobParameters2 = at(offsetof(RunFragment, jobParameters2));
    start.jobParameters1 = at(offsetof(RunFragment, jobParameters1));
    start.scene = scene->address();
    start.statistics = statistics;
    start.busyFlag = at(offsetof(RunFragment, busyFlag));
    start.tilerOverflowCount = at(offsetof(RunFragment, tilerOverflowCount));
    start.unknownPointer = at(offsetof(RunFragment, unknownPointee));
    start.workQueue = fragment.queue().address();
    start.workItem = block.address();
    start.vmSlot = slot;
    start.unknown50 = 1;
    start.eventGeneration = number_;
    start.bufferSlot = scene->slot();
    start.eventSequence = fragment.number();
    start.unknown758Flag = at(offsetof(RunFragment, unknown758Flag));
    start.unknownJobBuffer = at(offsetof(RunFragment, unknownBuffer0));
    start.attachments = submitting.fragmentAttachments;
    start.counter = fragmentCount;
    start.notifierBuffer = notifierBuffer;
    auto began = steps.add(start);
    waitAndTime<RunFragment>(steps, block.address(), step::kWaitForFragment,
                             fragment.queue().address(), at(offsetof(RunFragment, unknownTime)),
                             static_cast<bool>(fragmentTimes));
    FinalizeFragment end{};
    end.header = step::kFinalizeFragment;
    end.firmwareStamp = fragmentPoint.firmwareStamp;
    end.stampValue = fragmentPoint.value;
    end.scene = scene->address();
    end.buffer = scene->buffer();
    end.unknown2C = 1;
    end.statistics = statistics;
    end.unknownPointer = at(offsetof(RunFragment, unknownPointee));
    end.busyFlag = at(offsetof(RunFragment, busyFlag));
    end.workQueue = fragment.queue().address();
    end.workItem = block.address();
    end.vmSlot = slot;
    end.unknown758Flag = at(offsetof(RunFragment, unknown758Flag));
    end.restartBranchOffset = backTo(began, steps);
    end.hasAttachments = submitting.fragmentAttachments.count ? 1 : 0;
    steps.add(end);
    steps.add(step::kRetire);
    auto sequence = steps.build(heaps.own);
    job.microsequence = sequence.address();
    job.microsequenceSize = static_cast<uint32_t>(steps.size());

    Work work{.object = std::move(block), .more = {}, .kept = std::move(fragmentTimes.kept)};
    work.more.push_back(std::move(sequence));
    work.more.push_back(std::move(framebufferMemory));
    work.kept.push_back(scene);
    work.kept.push_back(times);
    work.submission = submitting.submission;
    fragment.add(std::move(work));
  }

  if (scene->rebind() || grew) {
    auto block = heaps.own.allocate(sizeof(BindTilerBuffer));
    block.as<BindTilerBuffer>() = {.tag = Command::kBindTilerBuffer,
                                   .vmSlot = slot,
                                   .bufferSlot = scene->slot(),
                                   .unknownC = 0,
                                   .blockCount = tiler_.blocks(),
                                   .buffer = scene->buffer(),
                                   .stampValue = vertexPoint.value};
    vertex.prepare(std::move(block), {scene});
  }

  auto block = heaps.gpuRead.allocate(sizeof(RunVertex));
  auto &job = block.as<RunVertex>();
  auto at = [&](size_t offset) { return block.address() + offset; };
  auto statistics = gpu_.statistics(Pipe::kVertex);

  job.tag = Command::kRunVertex;
  job.counter = vertexCount;
  job.vmSlot = slot;
  job.notifier = notifier_.address();
  job.bufferSlot = scene->slot();
  job.buffer = scene->buffer();
  job.scene = scene->address();
  job.tilerMemory = scene->kernelBuffer();

  auto &first = job.jobParameters1;
  first.unknown0 = 0x200;
  first.unknown8 = 1e-20f;
  first.unknownC = 1e-20f;
  first.tilerTilemap = scene->tilemap();
  first.clusterTilemaps = scene->clusterTilemaps();
  first.parameterTable = scene->parameterTable();
  first.tilerHeap = scene->heap() | (uint64_t{1} << 63);
  first.iogpuUnknown54 = 0x3a0012006b0003;
  first.iogpuUnknown56 = 1;
  first.utileConfig = utileConfiguration;
  first.multisampleControl = render.ppp_multisamplectl;
  first.tilerLayers = scene->layers();
  first.clusterLayers = scene->clusterLayers();
  first.coreMask[0] = gpu_.identity().coreMask[0];
  first.coreMask[1] = gpu_.identity().coreMask[1];
  first.preempt1 = scene->preempt(0);
  first.preempt2 = scene->preempt(1);
  first.unknown80 = 1;
  first.preempt3 = scene->preempt(2) | (uint64_t{4} << 48);
  first.controlStreamBase = render.vdm_ctrl_stream_base;
  if (gpu_.identity().clusters > 1) {
    first.cluster1 = scene->cluster(0) | (uint64_t{tiling.clusterStride} << 50);
    first.cluster2 = scene->cluster(1);
    first.cluster3 = scene->cluster(2);
    first.cluster4 = scene->cluster(3) | (uint64_t{3} << 60);
  }
  first.tilingControl = kTilingControl | (clustered ? 0 : kOneCluster);
  first.shaderBase = shaders_;
  first.unknownF0 = 0x1c + aligned(tiling.clusterBlocks, 4);
  first.unknownF8 = 0x8c60;
  first.helperProgram = render.vertex_helper.binary;
  first.helperArgument = render.vertex_helper.data;
  first.unknown118 = 0x1c;

  job.tiling = tiling.parameters;
  job.parameterTable = scene->parameterTable();
  job.parameterTableSize = tiling.parameterTableSize;
  job.fragmentStampSlot = fragmentPoint.slot;
  job.fragmentStampValue = fragmentPoint.value;
  job.jobParameters2.preempt1 = scene->preempt(0);
  job.encoder = encoder;
  job.usesScratch = (render.flags & DRM_ASAHI_RENDER_VERTEX_SCRATCH) ? 1 : 0;
  job.meta = jobMeta(vertex, last);
  job.timestampPointers = {.startAddress =
                               times->address() + offsetof(RenderTimestamps, vertex.start),
                           .endAddress = times->address() + offsetof(RenderTimestamps, vertex.end)};
  job.userTimestampPointers = vertexTimes.addresses;
  job.clientSequence = static_cast<uint8_t>(number_);

  Steps steps;
  StartVertex start{};
  start.header = step::kStartVertex;
  start.tiling = at(offsetof(RunVertex, tiling));
  start.jobParameters1 = at(offsetof(RunVertex, jobParameters1));
  start.buffer = scene->buffer();
  start.scene = scene->address();
  start.statistics = statistics;
  start.workQueue = vertex.queue().address();
  start.vmSlot = slot;
  start.unknown38 = 1;
  start.eventGeneration = number_;
  start.bufferSlot = scene->slot();
  start.eventSequence = vertex.number();
  start.unknownPointer = at(offsetof(RunVertex, unknownPointee));
  start.unknownJobBuffer = at(offsetof(RunVertex, unknownBuffer0));
  start.attachments = submitting.vertexAttachments;
  start.counter = vertexCount;
  start.notifierBuffer = notifierBuffer;
  start.unknown178 = clustered ? 0 : 1;
  auto began = steps.add(start);
  waitAndTime<RunVertex>(steps, block.address(), step::kWaitForVertex, vertex.queue().address(),
                         at(offsetof(RunVertex, unknownTime)), static_cast<bool>(vertexTimes));
  FinalizeVertex end{};
  end.header = step::kFinalizeVertex;
  end.scene = scene->address();
  end.buffer = scene->buffer();
  end.statistics = statistics;
  end.workQueue = vertex.queue().address();
  end.vmSlot = slot;
  end.unknownPointer = at(offsetof(RunVertex, unknownPointee));
  end.firmwareStamp = vertexPoint.firmwareStamp;
  end.stampValue = vertexPoint.value;
  end.restartBranchOffset = backTo(began, steps);
  end.hasAttachments = submitting.vertexAttachments.count ? 1 : 0;
  steps.add(end);
  steps.add(step::kRetire);
  auto sequence = steps.build(heaps.own);
  job.microsequence = sequence.address();
  job.microsequenceSize = static_cast<uint32_t>(steps.size());

  Work work{.object = std::move(block), .more = {}, .kept = std::move(vertexTimes.kept)};
  work.more.push_back(std::move(sequence));
  work.kept.push_back(scene);
  work.kept.push_back(times);
  work.submission = submitting.submission;
  vertex.add(std::move(work));
  tiler_.count();
}
} // namespace desktop::apple_gpu
